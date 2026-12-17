"""Optional install over VitaShell's FTP server (the player starts it with SELECT in VitaShell; port 1337).
The procedure of the project's device deploy tool, made general:

  data  ux0:data/<...>/ <- the staged data folder: small files uploaded and read back in full (SHA-256), disc files
        checked by size (LIST); files already there with the right size are kept (resumable). Nothing is deleted.
  app   if ux0:app/<TITLE_ID>/ exists: fresh backup of its eboot.bin (local), upload to a temporary name + read-back,
        the old eboot renamed to a unique eboot.bin.bak-<nonce>, the new one promoted, final read-back; a failed
        rename restores the old eboot. Otherwise the VPK is uploaded to ux0:data/<title>/install/ and the player
        installs it in VitaShell. The converter never installs a package itself and never starts the game.
VitaShell's server: LIST (not NLST), paths /ux0:/..., passive mode."""
import ftplib
import hashlib
import io
import json
import os
import posixpath
import secrets
import time

SMALL = 16 << 20


class InstallError(Exception):
    pass


def _req(v, why):
    if not v:
        raise InstallError(why)


def _sha(b):
    return hashlib.sha256(b).hexdigest()


class VitaFTP:
    def __init__(self, host, port=1337, timeout=20, log=print):
        self.host, self.port, self.log = host, int(port), log
        self.ftp = ftplib.FTP(timeout=timeout)
        self.ftp.connect(host, self.port, timeout=timeout)
        self.ftp.login()
        self.ftp.set_pasv(True)

    def close(self):
        try:
            self.ftp.quit()
        except (OSError, ftplib.Error, EOFError):
            pass

    def cwd(self, remote):
        self.ftp.cwd(remote)
        _req(self.ftp.pwd().rstrip("/") == remote.rstrip("/"), "unexpected remote directory " + remote)

    def listing(self):
        out = {}

        def add(line):
            f = line.split(None, 8)
            _req(len(f) == 9, "unexpected LIST line: " + line[:80])
            out[f[8]] = (f[0].startswith("d"), int(f[4]))
        self.ftp.retrlines("LIST", add)
        return out

    def readback(self, name, maximum=SMALL):
        data = bytearray()

        def add(b):
            _req(len(data) + len(b) <= maximum, "read-back too big: " + name)
            data.extend(b)
        self.ftp.retrbinary("RETR " + name, add, blocksize=65536)
        return bytes(data)

    def mkdirs(self, remote, made):
        parts = remote.strip("/").split("/")
        cur = "/" + parts[0]
        for p in parts[1:]:
            self.cwd(cur)
            here = self.listing()
            nxt = cur + "/" + p
            if p not in here:
                self.ftp.mkd(p)
                made.append(nxt)
            else:
                _req(here[p][0], "not a directory on the Vita: " + nxt)
            cur = nxt

    def exists_dir(self, remote):
        parent, name = posixpath.split(remote.rstrip("/"))
        try:
            self.cwd(parent)
        except ftplib.Error:
            return False
        e = self.listing().get(name)
        return bool(e and e[0])


def test(host, port=1337):
    """-> (ok, text) for the window's Test button: connects and lists ux0:"""
    try:
        v = VitaFTP(host, port, timeout=8)
        try:
            v.cwd("/ux0:")
            n = len(v.listing())
        finally:
            v.close()
        return True, "connected: ux0: has %d entries" % n
    except (OSError, ftplib.Error, EOFError, InstallError) as e:
        return False, "no connection to %s:%s (%s) - start VitaShell's FTP server (SELECT) and check the address" % (
            host, port, e)


def _remote_root(data_root):
    dev, rest = data_root.split(":", 1)
    return "/%s:/%s" % (dev, rest.strip("/"))


def install(host, port, data_dir, data_root, vpk, title_id, receipt_dir, progress=None, log=print):
    """data_dir: the staged local folder for data_root; -> receipt dict (also written to receipt_dir)"""
    r = {"host": "%s:%s" % (host, port), "title_id": title_id, "created_dirs": [], "data": [], "started":
         time.strftime("%Y-%m-%d %H:%M:%S")}
    os.makedirs(receipt_dir, exist_ok=True)
    v = VitaFTP(host, port, log=log)
    try:
        root = _remote_root(data_root)
        v.mkdirs(root, r["created_dirs"])
        # 1. small files: upload + full read-back
        for name in sorted(os.listdir(data_dir)):
            p = os.path.join(data_dir, name)
            if not os.path.isfile(p):
                continue
            body = open(p, "rb").read()
            v.cwd(root)
            here = v.listing()
            if name in here and here[name][1] == len(body) and _sha(v.readback(name)) == _sha(body):
                r["data"].append({"remote": root + "/" + name, "bytes": len(body), "kept": True})
                continue
            v.ftp.storbinary("STOR " + name, io.BytesIO(body), blocksize=65536)
            _req(v.readback(name) == body, "read-back differs: " + name)
            r["data"].append({"remote": root + "/" + name, "bytes": len(body), "sha256": _sha(body)})
        # 2. disc files: by size
        disc = os.path.join(data_dir, "disc")
        files = []
        for dp, _dn, fn in os.walk(disc):
            for f in fn:
                files.append(os.path.relpath(os.path.join(dp, f), disc).replace("\\", "/"))
        files.sort()
        total = sum(os.path.getsize(os.path.join(disc, f)) for f in files)
        sent = done = 0
        seen = set()
        for rel in files:
            src = os.path.join(disc, rel)
            size = os.path.getsize(src)
            rdir = posixpath.dirname(root + "/disc/" + rel)
            if rdir not in seen:
                v.mkdirs(rdir, r["created_dirs"])
                seen.add(rdir)
            v.cwd(rdir)
            name = posixpath.basename(rel)
            cur = v.listing()
            if not (name in cur and cur[name][1] == size):
                with open(src, "rb") as f:
                    v.ftp.storbinary("STOR " + name, f, blocksize=262144)
                cur = v.listing()
                _req(name in cur and cur[name][1] == size, "size differs on the Vita after upload: " + rel)
                sent += size
            done += size
            if progress:
                progress.pct("install", done, total, "bytes")
        r["disc"] = {"files": len(files), "bytes": total, "sent": sent}
        # 3. the app
        app = "/ux0:/app/" + title_id
        if v.exists_dir(app):
            r["app"] = _update_eboot(v, app, vpk_eboot(vpk), receipt_dir)
        else:
            inst = root + "/install"
            v.mkdirs(inst, r["created_dirs"])
            v.cwd(inst)
            with open(vpk, "rb") as f:
                v.ftp.storbinary("STOR " + os.path.basename(vpk), f, blocksize=262144)
            _req(v.listing().get(os.path.basename(vpk), (0, -1))[1] == os.path.getsize(vpk), "VPK size differs")
            r["app"] = {"vpk_uploaded": inst + "/" + os.path.basename(vpk),
                        "next": "install it with VitaShell (open the file, press X)"}
        r["ok"] = True
    finally:
        v.close()
        with open(os.path.join(receipt_dir, "install-%s.json" % time.strftime("%Y%m%d-%H%M%S")), "w") as f:
            json.dump(r, f, indent=1)
    return r


def vpk_eboot(vpk):
    import zipfile
    with zipfile.ZipFile(vpk) as z:
        return z.read("eboot.bin")


def _update_eboot(v, app, new, receipt_dir):
    v.cwd(app)
    old = v.readback("eboot.bin", maximum=64 << 20)
    with open(os.path.join(receipt_dir, "backup-eboot-%s.bin" % _sha(old)[:12]), "wb") as f:
        f.write(old)
    if old == new:
        return {"eboot": "already installed", "sha256": _sha(new)}
    nonce = secrets.token_hex(8)
    temp, backup = ".ps2rc-%s.part" % nonce, "eboot.bin.bak-" + nonce
    here = v.listing()
    _req("eboot.bin" in here and temp not in here and backup not in here, "app folder names occupied")
    v.ftp.storbinary("STOR " + temp, io.BytesIO(new), blocksize=65536)
    _req(v.readback(temp, maximum=64 << 20) == new, "temporary eboot read-back differs")
    try:
        v.ftp.rename("eboot.bin", backup)
        v.ftp.rename(temp, "eboot.bin")
    except (OSError, ftplib.Error, EOFError):
        cur = v.listing()
        if "eboot.bin" not in cur and backup in cur:
            v.ftp.rename(backup, "eboot.bin")
        raise
    _req(v.readback("eboot.bin", maximum=64 << 20) == new, "installed eboot read-back differs")
    _req(v.readback(backup, maximum=64 << 20) == old, "remote backup differs")
    return {"eboot": "updated", "sha256": _sha(new), "old_sha256": _sha(old), "remote_backup": backup}
