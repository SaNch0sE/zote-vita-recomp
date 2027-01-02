#!/usr/bin/env python3
"""zoe.py - Zone of the Enders (PS2, PAL, SLES-50111) for the PS Vita, from your own disc image.

    python3 zoe.py check                   what this computer still needs
    python3 zoe.py data DISC.iso           the game's files for the Vita: folder zoe-vita and the same as a zip
    python3 zoe.py vpk DISC.iso            the app, zone-of-the-enders-VERSION.vpk
    python3 zoe.py all DISC.iso            both

Everything goes to ./out (--out DIR). What was finished before is not made again. Both results are made from your disc:
they are for you alone.

data needs Python 3.11 and an ffmpeg with libx264. vpk needs Linux (Windows: WSL), VitaSDK and the Python packages of
docs/zoe/requirements.txt."""
import argparse
import hashlib
import importlib.util
import os
import shutil
import subprocess
import sys
import zipfile

VERSION = "1.0.1"
SHOWN = "01.01"                                          # the same as the console wants it
PACK, TITLE_ID, TITLE = "SLES-50111_v1.00", "ZOEV00001", "Zone of the Enders"
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "tree", "src")
TOOLS = os.path.join(SRC, "games", PACK, "tools")
sys.path[:0] = [HERE, SRC]
MODULES = {"elftools": "pyelftools"}
# the fast translation: what every test and measurement was made with
VARIANT = ["--exempt", "--variant", "v5s4y3rxml", "--rlive", "--mbsel", "all"]
LEVERS = "mb,be,cv,mbn"


class Stop(Exception):
    pass


def say(s):
    print(s, flush=True)


def run(argv, log, env=None, cwd=None):
    with open(log, "ab") as f:
        r = subprocess.run(argv, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, cwd=cwd, env=dict(os.environ, **(env or {})))
    if r.returncode:
        with open(log, errors="replace") as f:
            tail = f.read()[-2500:]
        raise Stop("%s\n\nThis step failed. All of its output: %s" % (tail, log))


# ---------------------------------------------------------------- what is needed
def find_ffmpeg(given):
    tried = [given] if given else [shutil.which("ffmpeg")]
    if not given and importlib.util.find_spec("imageio_ffmpeg"):
        import imageio_ffmpeg
        tried.append(imageio_ffmpeg.get_ffmpeg_exe())
    for f in filter(None, tried):
        try:
            r = subprocess.run([f, "-hide_banner", "-encoders"], capture_output=True, text=True)
        except OSError:
            continue
        if " libx264 " in r.stdout:
            return f
    raise Stop("No ffmpeg with libx264 (%s). Some systems leave libx264 out; this brings one that has it:\n"
               "    python3 -m pip install imageio-ffmpeg" % (", ".join(filter(None, tried)) or "none installed"))


def find_sdk(given):
    from ps2rc_vita import toolchain
    try:
        sdk, _ = toolchain.detect(given)
    except toolchain.ToolchainError as e:
        raise Stop("%s\nInstall VitaSDK (vitasdk.org) and set VITASDK, or give --vitasdk DIR." % e)
    return sdk


def need_for_vpk(a):
    if os.name != "posix":
        raise Stop("The app can only be built on Linux; on Windows use WSL. `data` works anywhere.")
    gone = [pip for mod, pip in MODULES.items() if not importlib.util.find_spec(mod)]
    if gone:
        raise Stop("Python packages missing: %s\n    python3 -m pip install -r docs/zoe/requirements.txt" % ", ".join(gone))
    return find_sdk(a.vitasdk)


def check(a):
    if sys.version_info < (3, 11):
        raise Stop("Python 3.11 or newer is needed, this is %d.%d" % sys.version_info[:2])
    bad = 0
    for what, f in (("data", lambda: "ffmpeg: " + find_ffmpeg(a.ffmpeg)), ("vpk", lambda: "VitaSDK: " + need_for_vpk(a).root)):
        try:
            say("%-5s ready, %s" % (what, f()))
        except Stop as e:
            bad = 1
            say("%-5s NOT ready: %s" % (what, e))
    return bad


# ---------------------------------------------------------------- the disc
def open_disc(path):
    from ps2rc import pack
    from ps2rc.convert import disc as D
    if not os.path.isfile(path):
        raise Stop("%s: no such file" % path)
    try:
        d = D.open_disc(path)
        boot = d.find("SLES_501.11")
        data = d.read(boot) if boot else b""
    except Exception as e:                               # whatever a broken image leads to
        raise Stop("%s is not a disc image this tool can read (an .iso of the whole disc): %s" % (path, e))
    if hashlib.sha256(data).hexdigest() != pack.load(PACK).get("verify.elf_sha256"):
        raise Stop("%s: not the disc that is supported, the European SLES-50111, version 1.00%s" %
                   (path, "" if boot else " (the American one is not yet)"))
    return D, d


class Part:
    """one file of the disc, open for reading"""
    def __init__(self, d, f):
        self.d, self.f, self.at = d, f, 0

    def seek(self, at):
        self.at = at

    def read(self, n):
        n = max(0, min(n, self.f.size - self.at))
        first, last = self.at // 2048, (self.at + n + 2047) // 2048
        b = self.d.iso.read_sectors(self.f.lsn + first, last - first)[self.at % 2048:][:n] if n else b""
        self.at += n
        return b


def rel(f):
    return f.rel.replace("\\", "/")


def make_data(a, out):
    ffmpeg = find_ffmpeg(a.ffmpeg)
    D, d = open_disc(a.iso)
    sys.path.insert(0, TOOLS)
    import cut
    import movies
    to = os.path.join(out, "zoe-vita")
    say("1/4 the disc's files")
    for f in d.files:
        if rel(f) == "ZOE.DAT":
            continue
        p = os.path.join(to, "disc", rel(f))
        if os.path.exists(p) and os.path.getsize(p) == f.size:
            continue
        os.makedirs(os.path.dirname(p), exist_ok=True)
        d.copy_to(f, p + ".part")
        os.replace(p + ".part", p)
    with open(os.path.join(to, "discmap.txt"), "w", newline="\n") as o:
        o.write(d.discmap_text())
    with open(os.path.join(to, "iso_meta.bin"), "wb") as o:
        o.write(D.iso_meta(d, "real"))
    big, whole = d.find("ZOE.DAT"), os.path.join(to, "disc", "ZOE.DAT")
    say("2/4 the movies, for the Vita's decoder: some minutes")
    try:
        movies.make(Part(d, big), os.path.join(to, "movies"), ffmpeg)
    except (SystemExit, OSError, subprocess.CalledProcessError) as e:
        raise Stop("the movies were not made: %s" % e)
    say("3/4 the big file, without the old movie pictures: about a minute")
    if cut.size_of_whole(whole) != big.size:
        try:
            cut.cut(Part(d, big), big.size, os.path.join(to, "movies"), whole)
        except ValueError as e:
            raise Stop("%s" % e)
    say("4/4 the zip")
    z = os.path.join(out, "zoe-vita-data-%s.zip" % VERSION)
    with zipfile.ZipFile(z + ".part", "w", zipfile.ZIP_STORED) as o:       # stored: the Vita unpacks it much faster
        for base, dirs, names in os.walk(to):
            dirs.sort()
            for n in sorted(names):
                p = os.path.join(base, n)
                if not n.endswith(".part"):
                    o.write(p, "zoe-vita/" + os.path.relpath(p, to).replace(os.sep, "/"))
    os.replace(z + ".part", z)
    return ["%s\n    unpack it to ux0:data/, so that there is ux0:data/zoe-vita/disc/ZOE.DAT" % z]


# ---------------------------------------------------------------- the app
def make_vpk(a, out):
    sdk = need_for_vpk(a)
    _, d = open_disc(a.iso)
    work, logs = os.path.join(out, "work"), os.path.join(out, "logs")
    game, disc = os.path.join(work, "zoe_pal"), os.path.join(work, "disc")
    for p in (game, logs):
        os.makedirs(p, exist_ok=True)
    for f in d.files:                                    # what the translation reads: all but the big one
        if rel(f) != "ZOE.DAT":
            p = os.path.join(disc, rel(f))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            d.copy_to(f, p)
    elf = os.path.join(disc, "SLES_501.11")
    env = {"PS2RC_WORK": work, "PS2RC_LOCAL": os.path.join(work, "none.toml"), "PS2RC_DISC": disc, "PYTHONPATH": SRC,
           "PATH": os.path.dirname(sys.executable) + os.pathsep + os.environ["PATH"]}
    py, jobs, trans, host, vita = sys.executable, str(a.jobs), os.path.join(game, "trans"), os.path.join(work, "host"), os.path.join(work, "vita")

    def log(name):
        p = os.path.join(logs, name + ".txt")
        open(p, "w").close()
        return p
    say("1/4 looks at the program")
    run([py, os.path.join(TOOLS, "trapset.py"), elf, os.path.join(game, "trapset.txt")], log("1-look"), env)
    run([py, os.path.join(TOOLS, "non_abi.py"), elf, os.path.join(game, "non_abi.json")], os.path.join(logs, "1-look.txt"), env)
    say("2/4 translates it to C")
    run([py, os.path.join(TOOLS, "modules.py"), disc, os.path.join(game, "modules")], log("2-translate"), env)
    run([py, os.path.join(SRC, "ps2rc", "pipeline", "translate.py"), "--pack", PACK, "--out", trans] + VARIANT,
        os.path.join(logs, "2-translate.txt"), env, SRC)
    say("3/4 adds what stands in for the PS2")
    run(["bash", os.path.join(SRC, "mk", "build.sh"), "--pack", PACK, "host", jobs], log("3-prepare"),
        dict(env, Y_HDR=LEVERS, TRANS=trans, BDIR=host, PREPARE_ONLY="1"), SRC)
    say("4/4 compiles it for the Vita: this takes longest")
    run([py, os.path.join(HERE, "tree", "vita", "bare", "build.py"), "--pack", PACK, "--host", host, "--out", vita, "--title-id", TITLE_ID,
         "--title", TITLE, "--version", SHOWN, "--root", "ux0:data/zoe-vita", "--jobs", jobs, "--vitasdk", sdk.root, "--maskbase", "--y", LEVERS,
         "--draw", "zoe"], log("4-compile"), dict(env, VITASDK=sdk.root))
    vpk = os.path.join(out, "zone-of-the-enders-%s.vpk" % VERSION)
    shutil.copyfile(os.path.join(vita, "bare.vpk"), vpk)
    return ["%s\n    install it with VitaShell" % vpk]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("what", choices=("check", "data", "vpk", "all"))
    p.add_argument("iso", nargs="?")
    p.add_argument("--out", default="out")
    p.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) * 5 // 8), help="compilers at a time (default: %(default)s)")
    p.add_argument("--ffmpeg")
    p.add_argument("--vitasdk")
    a = p.parse_args()
    try:
        if a.what == "check":
            return check(a)
        if not a.iso:
            p.error("which disc image?")
        out, made = os.path.abspath(a.out), []
        os.makedirs(out, exist_ok=True)
        if a.what != "vpk":
            made += make_data(a, out)
        if a.what != "data":
            made += make_vpk(a, out)
    except Stop as e:
        say("\n%s" % e)
        return 1
    say("\nMade from your own disc, for you alone:\n  " + "\n  ".join(made))
    return 0


if __name__ == "__main__":
    sys.exit(main())
