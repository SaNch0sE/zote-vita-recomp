"""PS2RC-Vita converter: the player's PS2 disc image -> a PS Vita package (VPK) + the game's data folder, built on the
player's PC with a VitaSDK subset. Reuses the PS2RC converter core (identify, ISO reader, analysis, translation,
generators) from the frozen runtime tree; replaces the PSP build / EBOOT / folder steps.

Layout (all relative to the converter folder, no absolute paths):
    ps2rc_vita/          this package
    tree/src/            translator + core HLE + runtime + game packs (ps2rc, games/, hle/, runtime/, audio/)
    tree/vita/           the Vita platform layer, glue and the Vita profile lists
    vendor/              pure-Python helpers (pyelftools)
    toolchain/vitasdk/   the bundled VitaSDK subset (release app); else --vitasdk / VITASDK / C:/vitasdk
"""
import os
import sys

VERSION = "1.0.0"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TREE = os.path.join(ROOT, "tree")
SRC = os.path.join(TREE, "src")
VITA = os.path.join(TREE, "vita")
VENDOR = os.path.join(ROOT, "vendor")
PACKS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "packs")


def bootstrap():
    """The frozen tree's ps2rc package and the vendored helpers on sys.path (in this process and its children)."""
    for d in (VENDOR, SRC):
        if d not in sys.path:
            sys.path.insert(0, d)
    pp = [SRC, VENDOR] + ([os.environ["PYTHONPATH"]] if os.environ.get("PYTHONPATH") else [])
    os.environ["PYTHONPATH"] = os.pathsep.join(pp)
    os.environ["PYTHONNOUSERSITE"] = "1"                 # children see only the tree + vendor, like the app's Python
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
