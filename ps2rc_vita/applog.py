"""One log file of the converter, in the converter's own folder (next to "PS2RC-Vita Converter.exe"):

    PS2RC-Vita_Converter/ps2rc-vita-convert.log

Every start of the window or of the command line appends a block that begins with a line of "=" and the time; the
window, the conversion steps, warnings and errors (with Python tracebacks) go into it. When the file grows past
MAX_BYTES, its oldest part is dropped (the last KEEP_BYTES are kept), so it stays one file of a few MB. When the
converter's folder cannot be written (e.g. under Program Files), the file goes to %LOCALAPPDATA%/PS2RC-Vita/ instead.
The detailed logs of a conversion stay where they were (<output>/_ps2rc_vita_work/logs/).
No game data goes into the log: only file names, sizes, steps and messages."""
import os
import threading
import time
import traceback

from . import ROOT, VERSION

NAME = "ps2rc-vita-convert.log"
MAX_BYTES = 8 << 20
KEEP_BYTES = 4 << 20
_LOCK = threading.Lock()
_PATH = None


def app_folder():
    """the converter's folder: the bundle folder (parent of app/) when it holds the launcher, else the working folder"""
    parent = os.path.dirname(ROOT)
    for marker in ("PS2RC-Vita Converter.exe", "ps2rc-vita-convert.cmd"):
        if os.path.isfile(os.path.join(parent, marker)):
            return parent
    return ROOT


def _writable(d):
    try:
        p = os.path.join(d, NAME)
        with open(p, "a", encoding="utf-8"):
            pass
        return True
    except OSError:
        return False


def path():
    global _PATH
    if _PATH is None and os.environ.get("PS2RC_VITA_LOG"):       # tests: a log file of their own
        _PATH = os.environ["PS2RC_VITA_LOG"]
    if _PATH is None:
        d = app_folder()
        if not _writable(d):
            d = os.path.join(os.environ.get("LOCALAPPDATA") or os.path.expanduser("~"), "PS2RC-Vita")
            os.makedirs(d, exist_ok=True)
        _PATH = os.path.join(d, NAME)
    return _PATH


def _trim(p):
    try:
        if os.path.getsize(p) <= MAX_BYTES:
            return
        with open(p, "rb") as f:
            f.seek(-KEEP_BYTES, os.SEEK_END)
            tail = f.read()
        cut = tail.find(b"\n")
        with open(p + ".tmp", "wb") as f:
            f.write(b"(older lines dropped)\n" + tail[cut + 1:])
        os.replace(p + ".tmp", p)
    except OSError:
        pass


def write(text):
    """append lines (each with the time); never raises"""
    stamp = time.strftime("%H:%M:%S")
    lines = str(text).rstrip("\n").split("\n")
    try:
        with _LOCK:
            with open(path(), "a", encoding="utf-8", errors="replace") as f:
                for ln in lines:
                    f.write("%s  %s\n" % (stamp, ln))
    except OSError:
        pass


def start(what):
    """the header of one run: '=====' + date + what started + version"""
    p = path()
    _trim(p)
    try:
        with _LOCK:
            with open(p, "a", encoding="utf-8", errors="replace") as f:
                f.write("\n%s\n%s  %s, PS2RC-Vita converter %s\n" % ("=" * 100, time.strftime("%Y-%m-%d %H:%M:%S"),
                                                                     what, VERSION))
    except OSError:
        pass
    return p


def error(text, exc=None):
    if exc is not None:
        text = "%s\n%s" % (text, "".join(traceback.format_exception(type(exc), exc, exc.__traceback__)).rstrip())
    write("ERROR: " + text)


def event(ev):
    """a Progress event of the conversion (step / done / log / info / warn); percentages are left out"""
    k = ev[0]
    if k == "step":
        write("[%d/%d] %s" % (ev[1], ev[2], ev[4]))
    elif k == "done":
        write("      %s: %.1f s%s" % (ev[1], ev[2], " (kept)" if ev[3] else ""))
    elif k in ("log", "info"):
        write(ev[1])
    elif k == "warn":
        write("WARNING: " + ev[1])
