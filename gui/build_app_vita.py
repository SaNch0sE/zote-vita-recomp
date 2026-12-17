"""Assemble the standalone Windows PS2RC-Vita converter folder + zip (no installation for the player):

    PS2RC-Vita_Converter/
      PS2RC-Vita Converter.exe   launcher (gui/launcher.c) -> python\\pythonw.exe app\\gui\\run_gui.py
      ps2rc-vita-convert.cmd     command line: python\\python.exe -X utf8 app\\convert.py ...
      python/                    private CPython (copied from this installed one) + pyelftools + PySide6 (Qt Widgets)
      app/                       convert.py, ps2rc_vita/, gui/, tree/ (translator, runtime sources, the Vita layer, packs)
      toolchain/vitasdk/         the measured VitaSDK subset (tools/vitasdk_shiplist.py --copy)
      licenses/                  Python, pyelftools, Qt (LGPL), toolchain notes
      README.txt
    -> PS2RC-Vita_Converter_<version>_win64.zip + .sha256

    python -I -S -B gui/build_app_vita.py --out DIST --toolchain DIR [--private] [--no-qt] [--cc GCC] [--no-zip]

--private  the tree holds a private game pack candidate: the folder is marked PRIVATE_BUILD_DO_NOT_SHARE.txt
--no-qt    PySide6 is not installed here: the folder gets no window runtime (command line only; NOT a release) -
           for content scans (appscan) only, marked NO_WINDOW_RUNTIME.txt
Reuses the PS2RC 0.2.1 bundle helpers (gui/build_app.py: private Python, Qt pruning, licences, launcher, DLL check).
"""
import argparse
import fnmatch
import hashlib
import json
import os
import shutil
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, ROOT)
import build_app as ba    # noqa: E402
import ps2rc_vita          # noqa: E402

ps2rc_vita.bootstrap()

APP_TOP = ("convert.py", "ps2rc_vita", "gui", "tree")
# never into the app: developer tools, test runs, the never-shipped inputs, the PSP window and PSP-only parts of the
# tree, workshop documents
APP_SKIP = {"tree/vita/var_gxp", "tree/src/gui", "tree/src/docs", "tree/src/knowledge", "tree/src/skills", "tree/src/tests",
            "tree/src/tools", "tree/src/psp_exc", "tree/src/hle/psp",
            "tree/src/lib/psp_imgui", "gui/ffmpeg_min", "__pycache__"}
APP_SKIP_FILES = {"tree/vita/MANIFEST.sha256",
                  "tree/vita/PROVENANCE.json", "tree/CHANGES_v2.md", "gui/build_app.py", "gui/build_app_vita.py", "gui/build_requirements_qt.txt",
                  "gui/PROVENANCE_psp_0.2.1.txt", "tree/PROVENANCE.json", "tree/MANIFEST.sha256"}
# never into the app either, whatever the game: PSP-only parts and developer-only lists of every pack
APP_SKIP_GLOBS = ("tree/src/games/*/engine/*/psp/*", "tree/src/games/*/README.md", "tree/vita/packs/*/natives_*.txt",
                  "tree/vita/packs/*/*_nat.ld", "ps2rc_vita/packs/*.dev.cfg", "ps2rc_vita/packs/*.private.toml")
README = """PS2RC-Vita Converter %(v)s (Windows 10 1809+ / 11, 64-bit)

Converts YOUR OWN PS2 game disc image into a package (.vpk) and a data folder for YOUR OWN PS Vita, on this PC.
Nothing is uploaded. The results contain code and files made from your disc: never share them.

Start: "PS2RC-Vita Converter.exe" (window) or ps2rc-vita-convert.cmd <disc.iso> --out <folder> (command line).
Needs: a PS Vita that runs homebrew (VitaShell) and, on the Vita, libshacccg.suprx in ur0:data/.
Keep this folder together (python, app, toolchain). Licences of the parts: licenses/.
Log: ps2rc-vita-convert.log in this folder (window and command line; send it with a problem report).
Based on PS2RC by SandstoneDev. Free of charge.
"""


def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def _toml_val(v):
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, (int, float)):
        return repr(v)
    if isinstance(v, str):
        return json.dumps(v, ensure_ascii=False)
    if isinstance(v, list):
        return "[" + ", ".join(_toml_val(x) for x in v) + "]"
    if isinstance(v, dict):
        return "{ " + ", ".join("%s = %s" % (k, _toml_val(x)) for k, x in v.items()) + " }"
    raise TypeError(type(v))


def public_packs(pdir):
    """the app's Vita pack files keep only the profiles that need no private inputs (developer profiles, their
    natives and their run options go); the developer cfg files go too -> [rewritten files]"""
    try:
        import tomllib
    except ImportError:
        sys.exit("Python 3.11+ needed")
    done = []
    for f in sorted(os.listdir(pdir)) if os.path.isdir(pdir) else []:
        p = os.path.join(pdir, f)
        if f.endswith(".dev.cfg"):
            sys.exit("a developer cfg reached the app folder: %s (APP_SKIP_FILES)" % p)
        if not f.endswith(".toml"):
            continue
        d = tomllib.load(open(p, "rb"))
        d["profile"] = {k: v for k, v in d.get("profile", {}).items() if not v.get("private")}
        roots = {v.get("data_root") for v in d["profile"].values()}
        if len(roots) == 1 and None not in roots:
            d["app"]["data_root"] = roots.pop()
        used = {v.get("args") for v in d["profile"].values()}
        d["args"] = {k: v for k, v in d.get("args", {}).items() if k in used}
        lines = ["# PS2RC-Vita: the Vita side of game pack %s (facts + build choices; no game data)." % f[:-5]]
        for top, tab in d.items():
            if top == "profile":
                for pn, pt in tab.items():
                    lines.append("\n[profile.%s]" % pn)
                    lines += ["%s = %s" % (k, _toml_val(v)) for k, v in pt.items()]
                continue
            lines.append("\n[%s]" % top)
            lines += ["%s = %s" % (k, _toml_val(v)) for k, v in tab.items()]
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            fh.write("\n".join(lines) + "\n")
        tomllib.load(open(p, "rb"))                        # still valid
        done.append(f)
    return done


def fix_pth(pydir):
    """the private Python's ._pth (isolated mode: no PYTHONPATH): the converter's tree too, so the helper processes the
    conversion starts with this Python (python -m ps2rc.iop, the pack scripts) import ps2rc"""
    for f in os.listdir(pydir):
        if f.endswith("._pth"):
            p = os.path.join(pydir, f)
            lines = open(p, encoding="ascii").read().split()
            for extra in ("..\\app\\tree\\src",):
                if extra not in lines:
                    lines.append(extra)
            with open(p, "w", newline="\r\n") as fh:
                fh.write("\n".join(lines) + "\n")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("--toolchain", required=True, help="the VitaSDK subset folder")
    ap.add_argument("--source", default=ROOT, help="the audited public export (same layout as this folder: convert.py, "
                    "ps2rc_vita/, gui/, tree/); this working folder only with --private")
    ap.add_argument("--private", action="store_true")
    ap.add_argument("--no-qt", action="store_true")
    ap.add_argument("--licences", help="licence texts of the toolchain parts (tools/make_licences.py output)")
    ap.add_argument("--python-from", default=sys.base_prefix)
    ap.add_argument("--cc")
    ap.add_argument("--no-zip", action="store_true")
    ap.add_argument("--allow-missing", action="store_true")
    a = ap.parse_args(argv)
    src_root = os.path.abspath(a.source)
    if os.path.normcase(src_root) == os.path.normcase(ROOT) and not a.private:
        sys.exit("refused: a shareable zip is built only from the audited export (--source EXPORT); this working "
                 "folder holds private material (use --private for a build that never leaves this PC)")
    name = "PS2RC-Vita_Converter"
    out = os.path.abspath(os.path.join(a.out, name))
    if os.path.exists(out):
        sys.exit("%s exists; remove it first" % out)
    os.makedirs(out)
    sizes = {}
    # app/
    n = b = 0
    for top in APP_TOP:
        src = os.path.join(src_root, top)
        if os.path.isdir(src):
            def filt(rel, top=top):
                full = top + "/" + rel
                return full not in APP_SKIP_FILES and not any(fnmatch.fnmatch(full, g) for g in APP_SKIP_GLOBS)
            skip = {x[len(top) + 1:] for x in APP_SKIP if x.startswith(top + "/")}
            if top == "tree":                              # game packs: only those with a Vita pack file
                games = os.path.join(src, "src", "games")
                vita = {f[:-5] for f in os.listdir(os.path.join(src_root, "ps2rc_vita", "packs"))
                        if f.endswith(".toml") and not f.endswith(".private.toml")}
                skip |= {"src/games/" + g for g in os.listdir(games)
                         if os.path.isdir(os.path.join(games, g)) and g not in vita | {"_template"}}
            n1, b1 = ba.copytree(src, os.path.join(out, "app", top), skip_rel=skip, skip_names={"__pycache__"},
                                 filt=filt)
            n, b = n + n1, b + b1
        elif os.path.isfile(src):
            os.makedirs(os.path.join(out, "app"), exist_ok=True)
            shutil.copy2(src, os.path.join(out, "app", top))
            n, b = n + 1, b + os.path.getsize(src)
    sizes["app"] = b
    print("app: %d files, %.1f MB" % (n, b / 1e6))
    for t in public_packs(os.path.join(out, "app", "ps2rc_vita", "packs")):
        print("pack file without developer profiles: %s" % t)
    # python/
    if a.no_qt:
        ba.copy_qt = lambda site: None
    ba.copy_python(a.python_from, os.path.join(out, "python"), False)
    fix_pth(os.path.join(out, "python"))
    sizes["python"] = ba.du(os.path.join(out, "python"))
    print("python: %.1f MB%s" % (sizes["python"] / 1e6, " (NO Qt)" if a.no_qt else ""))
    # toolchain/
    ba.copytree(a.toolchain, os.path.join(out, "toolchain", "vitasdk"))
    sizes["toolchain"] = ba.du(os.path.join(out, "toolchain"))
    print("toolchain: %.1f MB (from %s)" % (sizes["toolchain"] / 1e6, a.toolchain))
    # licences
    lic = os.path.join(out, "licenses")
    os.makedirs(lic)
    for fn, dst in (("LICENSE", "PS2RC-Vita-LICENSE.txt"), ("NOTICE.md", "NOTICE.md")):
        if os.path.isfile(os.path.join(src_root, fn)):           # the project's own licence and third-party notice
            shutil.copy2(os.path.join(src_root, fn), os.path.join(lic, dst))
    # the project's documents next to app/README.md, so its links work (LICENSE, NOTICE, CONTRIBUTING, SECURITY,
    # TAKEDOWN), and the README of each game pack with a Vita pack file where the README links it
    # (tree/src/games/<pack>/README.md; the READMEs of the other packs stay out, APP_SKIP_GLOBS)
    for fn in ("README.md", "LICENSE", "NOTICE.md", "CONTRIBUTING.md", "SECURITY.md", "TAKEDOWN.md"):
        if os.path.isfile(os.path.join(src_root, fn)):
            shutil.copy2(os.path.join(src_root, fn), os.path.join(out, "app", fn))
    gdir = os.path.join(src_root, "tree", "src", "games")
    for g in sorted(os.listdir(gdir)) if os.path.isdir(gdir) else []:
        rd = os.path.join(gdir, g, "README.md")
        dst = os.path.join(out, "app", "tree", "src", "games", g)
        if os.path.isfile(rd) and os.path.isdir(dst) and \
                os.path.isfile(os.path.join(out, "app", "ps2rc_vita", "packs", g + ".toml")):
            shutil.copy2(rd, os.path.join(dst, "README.md"))
    if os.path.exists(os.path.join(a.python_from, "LICENSE.txt")):
        shutil.copy2(os.path.join(a.python_from, "LICENSE.txt"), os.path.join(lic, "Python-LICENSE.txt"))
    os.makedirs(os.path.join(lic, "pyelftools"))
    shutil.copy2(os.path.join(ROOT, "vendor", "LICENSE"), os.path.join(lic, "pyelftools", "LICENSE"))
    ba.package_licences(os.path.join(out, "python", "Lib", "site-packages"), lic)
    if not a.no_qt:
        ba.qt_licences(lic)
    if a.licences:
        ba.copytree(a.licences, os.path.join(lic, "vitasdk"))
    else:
        os.makedirs(os.path.join(lic, "vitasdk"))
        with open(os.path.join(lic, "vitasdk", "README.txt"), "w", newline="\r\n") as f:
            f.write("DRAFT: toolchain/vitasdk licence texts not added (build with --licences); not publishable.\n")
    with open(os.path.join(out, "README.txt"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write(README % {"v": ps2rc_vita.VERSION})
    # launcher + command line
    with open(os.path.join(out, "ps2rc-vita-convert.cmd"), "w", newline="\r\n") as f:
        f.write('@echo off\n"%~dp0python\\python.exe" -X utf8 "%~dp0app\\convert.py" %*\n')
    exe = os.path.join(out, "PS2RC-Vita Converter.exe")
    cc = ba.find_cc(a.cc)
    ico = None if a.no_qt else ba.make_icon(out)
    if not (cc and ba.build_launcher(cc, exe, ico)):
        with open(os.path.join(out, "PS2RC-Vita Converter.cmd"), "w", newline="\r\n") as f:
            f.write('@echo off\nstart "" "%~dp0python\\pythonw.exe" "%~dp0app\\gui\\run_gui.py"\n')
        print("launcher: no working C compiler - PS2RC-Vita Converter.cmd instead")
    else:
        print("launcher: %s (%d bytes)" % (exe, os.path.getsize(exe)))
    if ico and os.path.exists(ico):
        os.remove(ico)
    if a.private:
        with open(os.path.join(out, "PRIVATE_BUILD_DO_NOT_SHARE.txt"), "w") as f:
            f.write("This converter folder holds a private game pack candidate. For this PC only: never share it.\n")
    if a.no_qt:
        with open(os.path.join(out, "NO_WINDOW_RUNTIME.txt"), "w") as f:
            f.write("Built without Qt for Python: the window cannot start (command line only). Content-scan build, "
                    "not a release.\n")
    dep = ba.__dict__.get("bundle_deps") or __import__("bundle_deps")
    r = dep.check(out)
    for f, d, k in r["problems"]:
        print("MISSING on a clean Windows: %s needs %s (%s)" % (f, d, k))
    print("dependency check: %d files, %d problem(s)" % (r["files"], len(r["problems"])))
    if r["problems"] and not a.allow_missing:
        sys.exit("the folder would not run on a clean Windows")
    total = ba.du(out)
    print("folder: %s, %.1f MB (%s)" % (out, total / 1e6, ", ".join("%s %.1f MB" % kv for kv in
                                                                   ((k, v / 1e6) for k, v in sizes.items()))))
    if not a.no_zip:
        zp = os.path.join(a.out, "%s_%s_win64%s.zip" % (name, ps2rc_vita.VERSION,
                                                      "_PRIVATE_DO_NOT_SHARE" if a.private else ""))
        with zipfile.ZipFile(zp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for dp, _ds, fs in os.walk(out):
                for fn in sorted(fs):
                    p = os.path.join(dp, fn)
                    z.write(p, os.path.relpath(p, a.out).replace("\\", "/"))
        with open(zp + ".sha256", "w", newline="\n") as f:
            f.write("%s  %s\n" % (sha256(zp), os.path.basename(zp)))
        print("zip: %s, %.1f MB, sha256 %s" % (zp, os.path.getsize(zp) / 1e6, sha256(zp)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
