"""The VitaSDK the converter builds with: found, version-checked, and run as a pool of compile jobs.

Order: --vitasdk DIR / PS2RC_VITASDK, the app's toolchain/vitasdk, VITASDK, C:/vitasdk (the usual install).
Only native Windows (MinGW) or a native Linux/macOS VitaSDK: no WSL, no Docker."""
import concurrent.futures as cf
import os
import subprocess
import sys

from . import ROOT

WANT_GCC = "15.2.0"
MB_PER_JOB = 512                    # cc1 peak on the biggest generated unit (PSP measure 445 MB; ARM similar, I)


class ToolchainError(Exception):
    pass


def _exe(name):
    return name + (".exe" if os.name == "nt" else "")


class VitaSDK:
    def __init__(self, root):
        self.root = os.path.abspath(root)
        self.bin = os.path.join(self.root, "bin")

    def tool(self, name):
        p = os.path.join(self.bin, _exe(name))
        if not os.path.isfile(p):
            raise ToolchainError("VitaSDK at %s has no %s" % (self.root, _exe(name)))
        return p

    @property
    def gcc(self):
        return self.tool("arm-vita-eabi-gcc")

    def version(self):
        out = subprocess.run([self.gcc, "-dumpfullversion"], capture_output=True, text=True, **hidden())
        return out.stdout.strip()


def hidden():
    """no console windows from the GUI (PSP rule ps2rc/proc.py)"""
    if os.name != "nt":
        return {}
    si = subprocess.STARTUPINFO()
    si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = 0
    return {"startupinfo": si, "creationflags": 0x08000000 | 0x00004000}   # CREATE_NO_WINDOW | BELOW_NORMAL


def detect(given=None):
    tried = []
    cands = [given, os.environ.get("PS2RC_VITASDK"), os.path.join(ROOT, "toolchain", "vitasdk"),
             os.path.join(os.path.dirname(ROOT), "toolchain", "vitasdk"),     # the app folder: <bundle>/app + toolchain
             os.environ.get("VITASDK"), "C:/vitasdk" if os.name == "nt" else "/usr/local/vitasdk"]
    for c in cands:
        if not c:
            continue
        if os.path.isfile(os.path.join(c, "bin", _exe("arm-vita-eabi-gcc"))):
            return VitaSDK(c), tried
        tried.append("%s: no bin/%s" % (c, _exe("arm-vita-eabi-gcc")))
    raise ToolchainError("no VitaSDK found (tried: %s)" % "; ".join(tried))


def avail_mb():
    if os.name == "nt":
        import ctypes

        class MS(ctypes.Structure):
            _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]
        m = MS()
        m.dwLength = ctypes.sizeof(MS)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)):
            return int(m.ullAvailPhys // (1 << 20))
        return 0
    try:
        for ln in open("/proc/meminfo"):
            if ln.startswith("MemAvailable:"):
                return int(ln.split()[1]) // 1024
    except OSError:
        pass
    return 0


def jobs_for(wanted):
    a = avail_mb()
    return max(1, min(int(wanted), a // MB_PER_JOB if a else int(wanted)))


def run(argv, cwd, log_path):
    """one tool run; its output appended to log_path; -> returncode"""
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    with open(log_path, "ab") as lf:
        r = subprocess.run(argv, cwd=cwd, stdout=lf, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, **hidden())
    return r.returncode


def run_pool(jobs, njobs, progress=None, name="compile"):
    """jobs = [(key, argv, cwd, log_path)], biggest first by the caller -> {key: returncode}"""
    res = {}
    done = 0
    with cf.ThreadPoolExecutor(max_workers=njobs) as ex:
        futs = {ex.submit(run, a, c, lg): k for k, a, c, lg in jobs}
        for f in cf.as_completed(futs):
            res[futs[f]] = f.result()
            done += 1
            if progress is not None:
                progress.pct(name, done, len(jobs), "units")
                progress.check_cancel()
    return res
