"""Texts of the PS2RC-Vita converter window. English is here (the default); another language comes from
gui/lang/<code>.json: a JSON object with the same keys plus "_name" (the language's own name), "_errors" and "_steps".
A missing text falls back to English; `%s` placeholders must match. (Mechanism of the PS2RC 0.2.1 window.)"""
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))

T = {
    "app": "PS2RC-Vita Converter",
    "back": "< Back",
    "next": "Next >",
    "home": "Start page",
    "lang": "Language",
    "lang.system": "System default",
    "menu.view": "View",
    "menu.size": "Interface size",
    "menu.help": "Help",
    "menu.about": "About",
    "menu.update": "Check for a new version",
    "menu.licences": "Third-party licences",
    "size.small": "Small",
    "size.normal": "Normal",
    "size.large": "Large",
    "steps": ("Disc", "Output", "LiveArea", "Settings", "Controls", "Convert"),
    "home.h": "What do you want to do?",
    "home.sub": "Everything happens on this PC. Nothing is uploaded anywhere; the result is for your own PS Vita.",
    "home.convert": "Convert my disc",
    "home.convert.sub": "Your own PS2 disc image -> a package and a data folder for the PS Vita",
    "home.check": "Check a converted folder",
    "home.check.sub": "Check the files of a converted game against its list",
    "home.version": "Converter version %s",
    "home.needs": "Needs a PS Vita that runs homebrew (VitaShell).",
    "disc.h": "Which disc?",
    "disc.sub": "Choose the image of YOUR OWN PS2 game disc (.iso). Make it from your disc with any disc imaging program.",
    "disc.pick": "Choose disc image...",
    "disc.none": "No disc chosen yet.",
    "disc.checking": "Checking the disc...",
    "disc.ok": "Supported: %s (%s, version %s)",
    "disc.bad": "This disc cannot be converted: %s",
    "disc.types": "Disc images",
    "out.h": "Where should the result go?",
    "out.sub": "The converter writes a package (.vpk) and a data folder into a folder on this PC.",
    "out.pc": "Folder on this PC:",
    "out.browse": "Browse...",
    "out.target": "The result will be written to:  %s",
    "out.need": "Choose a folder.",
    "out.ftp": "Also send it to my PS Vita over Wi-Fi (VitaShell FTP)",
    "out.ftp.sub": ("Start VitaShell on the Vita and press SELECT: it shows the address (IP:port, e.g. 192.168.0.10:1337). The "
                    "data folder is copied, then the package (install it with VitaShell). Nothing on the Vita is "
                    "deleted; a converted game already installed gets its eboot.bin replaced (the old one is kept). Saves go to "
                    "ux0:data/PS2RCC001-saves/ - do not delete it; ux0:data/PS2RCC001 can be copied again or replaced."),
    "out.ftp.ip": "Vita address:",
    "out.ftp.port": "Port:",
    "out.ftp.test": "Test connection",
    "out.ftp.testing": "Connecting...",
    "la.h": "Your own look in the LiveArea (optional)",
    "la.sub": "The bubble and the start screen of the game on the Vita. Without a picture the converter's own art is used.",
    "la.title": "Title on the bubble",
    "la.title.bad": "1 to 127 bytes (UTF-8), no line breaks.",
    "la.slot.icon0": "Icon (bubble), 128 x 128",
    "la.slot.bg": "Background, 840 x 500",
    "la.slot.startup": "Start gate picture, 280 x 158",
    "la.slot.pic0": "Loading picture, 960 x 544 (optional)",
    "la.default": "Converter's own",
    "la.none": "None",
    "la.file": "My picture...",
    "la.fit": "Crop to fill",
    "la.disc": "Use pictures from my disc",
    "la.disc.sub": "On by default: the suggested pictures of your disc go into the slots you left empty. Pictures from YOUR disc stay on your PC and your Vita.",
    "la.disc.na": "(not available for this disc yet)",
    "la.preview": "Preview (960 x 544)",
    "la.reset": "Back to the converter's look",
    "la.bad": "Cannot read this picture: %s",
    "la.from_disc": "From my disc...",
    "la.crop": "Frame...",
    "la.disc.slot": "from your disc: %s",
    "la.disc.reading": "Reading pictures from your disc... %d so far",
    "la.disc.done": "%d pictures from your disc; the suggested ones went into the slots you had not set.",
    "la.disc.err": "Cannot read the pictures of this disc: %s",
    "la.disc.nosrc": "Pick your disc first (step Disc).",
    "gal.h": "Pictures from your game disc",
    "gal.show": "Show:",
    "gal.all": "All",
    "gal.loading": "Loading screens",
    "gal.title": "Title and splash screens",
    "gal.background": "Menu backgrounds",
    "gal.logo": "Logos",
    "gal.other": "Other pictures",
    "gal.note": "Read from your own disc image now; the pictures stay on this PC.",
    "gal.use": "Use this picture",
    "gal.reading_n": "Reading pictures from your game disc... %d so far",
    "gal.count": "%d pictures from your disc",
    "crop.h": "Drag the frame; drag a corner or use the mouse wheel to resize.",
    "crop.ok": "OK",
    "crop.cancel": "Cancel",
    "crop.reset": "Centre",
    "set.h": "Game settings",
    "set.sub": "Defaults show the game as the original PS2 version. You can change them later in ps2rc.cfg.",
    "set.reset": "Restore defaults",
    "set.changed": "%d changed",
    "ctl.h": "Controls on the PS Vita",
    "ctl.sub": "The game's own PS2 buttons stay. The Vita's touch screens give the missing L2 / R2 / L3 / R3.",
    "ctl.front": "Front screen",
    "ctl.rear": "Rear touch pad",
    "conv.h": "Ready to convert",
    "conv.summary": "Disc: %s\nOutput: %s\nTitle: %s",
    "conv.start": "Convert",
    "conv.stop": "Stop",
    "conv.open": "Open folder",
    "conv.more": "More options",
    "conv.jobs": "Compiler jobs:",
    "conv.profile": "Build profile:",
    "conv.private": "Developer inputs folder:",
    "conv.left": "About %s left",
    "conv.done": "Done in %s. Copy data/PS2RCC001 to ux0:data/ and install the .vpk with VitaShell. Saves go to ux0:data/PS2RCC001-saves/ - do not delete it; ux0:data/PS2RCC001 can be copied again or replaced.",
    "conv.done.ftp": "Done in %s and sent to the Vita. Install the package with VitaShell. Saves go to ux0:data/PS2RCC001-saves/ - do not delete it; ux0:data/PS2RCC001 can be copied again or replaced.",
    "conv.failed": "The conversion stopped.",
    "conv.what": "What to do: %s",
    "conv.log": "Details",
    "menu.log": "Open the log file",
    "conv.openlog": "Open the log file",
    "conv.logfile": "Log file: %s",
    "conv.copylog": "Copy log",
    "chk.h": "Check a converted folder",
    "chk.pick": "Choose the folder...",
    "chk.ok": "All %d files are as converted.",
    "chk.bad": "%d of %d files differ or are missing: %s",
    "about.text": ("PS2RC-Vita Converter %s\n\nBased on PS2RC by SandstoneDev. Free of charge; for converting your own "
                   "legally owned game disc on your own PC. The results must not be shared.\n\nPS2RC License 1.2. "
                   "Third-party parts: see Help > Third-party licences."),
    "upd.none": "You have the newest version (%s).",
    "upd.new": "Version %s is available: %s",
    "upd.err": "Could not check for a new version: %s",
}

ERRORS = {
    "input": "The file is not a disc image the converter can read.",
    "not_ps2": "This is not a PS2 game disc.",
    "no_pack": "This game is not supported by this converter version.",
    "version": "This version of the game is not supported.",
    "no_toolchain": "The converter's build tools are missing (toolchain folder).",
    "disk": "Not enough free space.",
    "step_failed": "A step of the conversion failed.",
    "compile": "Compiling failed.",
    "link": "Linking failed.",
    "self": "Making eboot.bin failed.",
    "vpk": "Packaging failed.",
    "options": "An option is wrong.",
    "cancelled": "Stopped.",
}


def _load(code):
    p = os.path.join(HERE, "lang", "%s.json" % code)
    try:
        with open(p, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


TEXTS = {"en": {}}
for _f in sorted(os.listdir(os.path.join(HERE, "lang"))) if os.path.isdir(os.path.join(HERE, "lang")) else []:
    if _f.endswith(".json"):
        TEXTS[_f[:-5]] = _load(_f[:-5])
LANGS = tuple([("en", "English")] + [(c, d.get("_name") or c) for c, d in sorted(TEXTS.items()) if c != "en"])


def tr(key, lang="en", *args):
    v = TEXTS.get(lang, {}).get(key)
    if v is None:
        v = T.get(key, key)
    if isinstance(v, list):
        v = tuple(v)
    if args:
        try:
            return v % args
        except (TypeError, ValueError):
            return T.get(key, key) % args
    return v


def error_text(code, message, hint, lang="en"):
    head = TEXTS.get(lang, {}).get("_errors", {}).get(code) or ERRORS.get(code) or ""
    return "\n".join(x for x in (head, message, (tr("conv.what", lang, hint) if hint else "")) if x)


def step_title(name, title, lang="en"):
    return TEXTS.get(lang, {}).get("_steps", {}).get(name) or title
