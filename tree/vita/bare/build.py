"""Vita build of a pack without a complete Vita renderer: the game's logic, nothing drawn (hle_vita_bare.c), or with
--draw FOLDER a picture from that folder's sources and the gxv layer (tree/vita/zoe).

    python tree/vita/bare/build.py --pack NAME --host DIR --out DIR [--title-id ID] [--title TEXT] [--root ux0:data/...]
                                   [--gen-opt "-O2"] [--jobs N] [--maskbase --y LEVERS] [--draw zoe]

--host is the build folder of `mk/build.sh --pack NAME host` (BDIR): its gen/ (hooks and trap set applied) and hle/ are
compiled again for the Vita, so both builds run the same translation. --maskbase and --y as patch_rt_header.py (for the
v5s4 translations). VITASDK or --vitasdk gives the compiler."""
import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VITA = os.path.dirname(HERE)
SRC = os.path.join(os.path.dirname(VITA), "src")
sys.path.insert(0, os.path.dirname(os.path.dirname(VITA)))
from ps2rc_vita import package, toolchain, velfpad  # noqa: E402

ARCH = ["-mcpu=cortex-a9", "-mfpu=neon", "-mfloat-abi=hard", "-mthumb"]
FP = ["-std=gnu11", "-frounding-math", "-ffp-contract=off", "-fno-fast-math", "-fno-math-errno", "-fno-strict-aliasing"]
LIBS = ["-lz", "-lm", "-lpthread"] + ["-l%s_stub" % s for s in (
    "SceIofilemgr", "SceLibKernel", "SceKernelThreadMgr", "SceProcessmgr", "SceSysmem", "SceRtc", "SceFiber",
    "SceSysmodule", "SceDisplay", "SceCtrl", "SceAppMgr", "ScePower")]
HOST_ONLY = {"hle_host.c", "gs_ref.c", "gs_ref.h", "zoe_ref.c", "zoe_draw_host.c", "zoe_movie_host.c", "rmb_check.c", "r5900_rt.h"}
DRAW_ONLY = {"zoe_draw.c"}                               # needs a back end
LOOPS = {"zoe_draw.c", "zd_gxm.c"}                      # small and busy: ARM code, not Thumb, and more unrolled
LOOPS_OPT = ["-O3", "-marm"]
DRAW_FILES = ("gxv.c", "gxv.h", "gxv_int.h", "gxv_shaders.h", "gxv_shaders_rt.c", "gxv_shader_src.c", "gxv_sha256.c",
              "svc_audio_out.c", "svc_audio_out.h")
DRAW_LIBS = ["-l%s_stub" % s for s in ("SceGxm", "SceShaccCg", "SceCommonDialog", "SceAudio", "SceTouch", "SceVideodec")] + ["-lSceVshBridge_stub_weak"]


def sync(src, dst, without=()):
    """copies only what changed, so unchanged units keep their objects; removes what is gone"""
    os.makedirs(dst, exist_ok=True)
    want = {f for f in os.listdir(src) if os.path.isfile(os.path.join(src, f)) and f not in HOST_ONLY and f not in without}
    for f in want:
        s, d = os.path.join(src, f), os.path.join(dst, f)
        if not os.path.exists(d) or open(s, "rb").read() != open(d, "rb").read():
            shutil.copyfile(s, d)
    return want


def digest(paths, extra):
    h = hashlib.sha256(repr(extra).encode())
    for p in paths:
        h.update(open(p, "rb").read())
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--pack", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--title-id", default="PS2RCB001")
    ap.add_argument("--title", default="PS2RC logic test")
    ap.add_argument("--version", default="01.00", help="as the console shows it, NN.NN")
    ap.add_argument("--root", default="ux0:data/ps2rc-bare")
    ap.add_argument("--gen-opt", default="-O2")
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--maskbase", action="store_true")
    ap.add_argument("--y", default="")
    ap.add_argument("--alias", default="call", choices=("call", "inline"), help="scratchpad and mirror addresses: patch_rt_header.py")
    ap.add_argument("--vitasdk")
    ap.add_argument("--fidst", action="store_true", help="the translation has lever fidst: --sample FROM-TO works")
    ap.add_argument("--draw", metavar="FOLDER", help="a folder of tree/vita with the pack's back end")
    a = ap.parse_args()
    sdk, _ = toolchain.detect(a.vitasdk)
    out, host = os.path.abspath(a.out), os.path.abspath(a.host)
    gen, hle, rt, logs = (os.path.join(out, d) for d in ("gen", "hle", "rt", "logs"))
    for d in (gen, hle, rt, logs, os.path.join(out, "obj")):
        os.makedirs(d, exist_ok=True)
    keep_gen = sync(os.path.join(host, "gen"), gen)
    keep_hle = sync(os.path.join(host, "hle"), hle, () if a.draw else DRAW_ONLY)
    for f in ("vita_ucontext.c", "vita_ucontext.S"):
        shutil.copyfile(os.path.join(VITA, "hle", f), os.path.join(hle, f))
    for f in ("hle_vita_bare.c", "pace.h"):
        shutil.copyfile(os.path.join(HERE, f), os.path.join(hle, f))
    keep_hle |= {"vita_ucontext.c", "vita_ucontext.S", "hle_vita_bare.c", "pace.h"}
    if a.draw:
        for f in [os.path.join(VITA, "hle", f) for f in DRAW_FILES] + glob.glob(os.path.join(VITA, a.draw, "*.[ch]")):
            shutil.copyfile(f, os.path.join(hle, os.path.basename(f)))
            keep_hle.add(os.path.basename(f))
    for d, keep in ((gen, keep_gen), (hle, keep_hle)):
        for f in set(os.listdir(d)) - keep:
            os.remove(os.path.join(d, f))
    subprocess.run([sys.executable, os.path.join(SRC, "ps2rc", "pipeline", "patch_rt_header.py"),
                    os.path.join(SRC, "runtime", "r5900_rt.h"), os.path.join(rt, "r5900_rt.h"), "--mode", "psp", "--alias",
                    a.alias] + (["--maskbase"] if a.maskbase else []) + (["--y", a.y] if a.y else []), check=True)
    inc = ["-I" + rt, "-I" + gen, "-I" + hle, "-I" + os.path.join(VITA, "inc")]
    cflags = {"gen": a.gen_opt.split() + ["-w"],
              "hle": ["-O2", "-g", "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-format-truncation",
                      "-include", os.path.join(VITA, "inc", "vita_compat.h"), '-DVITA_ROOT="%s/"' % a.root.rstrip("/"), "-ffile-prefix-map=%s=." % out]
              + (["-DHLE_FIDST"] if a.fidst else [])
              + [d for d in open(os.path.join(host, "hle_defs.txt")).read().split() if "HLE_TRANSLATION" not in d]
              if os.path.exists(os.path.join(host, "hle_defs.txt")) else None}
    if cflags["hle"] is None:
        sys.exit("no hle_defs.txt in %s: build the host harness first" % host)
    jobs, objs = [], []
    for kind, d in (("gen", gen), ("hle", hle)):
        heads = digest(sorted(glob.glob(d + "/*.h") + glob.glob(d + "/*.def") + glob.glob(rt + "/*.h")
                              + (glob.glob(gen + "/*.h") if kind == "hle" else [])), cflags[kind])
        for c in sorted(glob.glob(d + "/*.c") + glob.glob(d + "/*.S")):
            o = os.path.join(out, "obj", kind + "_" + os.path.basename(c).replace(".S", "_asm.c")[:-2] + ".o")
            objs.append(o)
            more = LOOPS_OPT if os.path.basename(c) in LOOPS else []
            key, stamp = digest([c], heads + " ".join(more)), o + ".key"
            if os.path.exists(o) and os.path.exists(stamp) and open(stamp).read() == key:
                continue
            if os.path.exists(stamp):
                os.remove(stamp)
            flags = ARCH if c.endswith(".S") else ARCH + FP + cflags[kind] + more + inc
            log = os.path.join(logs, os.path.basename(o) + ".txt")
            open(log, "w").close()
            jobs.append((os.path.getsize(c), (c, stamp, key, log), [sdk.gcc] + flags + ["-c", c, "-o", o]))
    jobs.sort(key=lambda j: -j[0])
    print("compile: %d of %d units" % (len(jobs), len(objs)), flush=True)
    res = toolchain.run_pool([(k, argv, out, k[3]) for _s, k, argv in jobs], toolchain.jobs_for(a.jobs))
    bad = 0
    for (c, stamp, key, log), rc in res.items():
        if rc:
            bad += 1
            if bad <= 3:
                print("FAILED %s\n%s" % (os.path.basename(c), open(log).read()[:3000]))
        else:
            open(stamp, "w").write(key)
    if bad:
        sys.exit("%d units failed" % bad)

    elf, log = os.path.join(out, "bare.elf"), os.path.join(logs, "link.txt")
    open(log, "w").close()

    def step(argv, what):
        if toolchain.run(argv, out, log):
            sys.exit("%s failed\n%s" % (what, open(log).read()[-3000:]))

    def link(extra):
        step([sdk.gcc] + ARCH + ["-Wl,-q", "-Wl,-Map," + elf + ".map", "-o", elf] + objs + extra + (DRAW_LIBS if a.draw else []) + LIBS, "link")
    link([])
    st = velfpad.check(elf)
    if st.pad:                                              # vita-elf-create needs room after the text
        c = os.path.join(out, "velf_pad.c")
        velfpad.write_pad(c, st.pad)
        step([sdk.gcc] + ARCH + ["-c", c, "-o", c[:-2] + ".o"], "pad")
        link([c[:-2] + ".o"])
        st = velfpad.check(elf)
        if st.pad:
            sys.exit("velf pad: " + st.text)
    velf, eboot = os.path.join(out, "bare.velf"), os.path.join(out, "eboot.bin")
    step([sdk.tool("vita-elf-create"), "-e", os.path.join(VITA, "module_config.yml"), elf, velf], "vita-elf-create")
    step([sdk.tool("vita-make-fself"), "-c", velf, eboot], "vita-make-fself")
    app = {"title": a.title, "title_id": a.title_id, "app_ver": a.version, "version": a.version, "category": "gd",
           "content_id": "EP9000-%s_00-PS2RCBARE0000000" % a.title_id}
    vpk = os.path.join(out, "bare.vpk")
    art = {}
    if a.draw:                                           # the pack's own LiveArea, if its back end has one
        for slot, name in package.MEMBERS.items():
            f = os.path.join(VITA, a.draw, "livearea", os.path.basename(name))
            if os.path.exists(f):
                art[slot] = f
    package.build_vpk(sdk, eboot, app, art, vpk, os.path.join(out, "pkg"), log)
    subprocess.run([sdk.tool("arm-vita-eabi-size"), elf])
    print("%s: %d bytes" % (os.path.basename(vpk), os.path.getsize(vpk)))


if __name__ == "__main__":
    main()
