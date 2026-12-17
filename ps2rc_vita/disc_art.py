"""Pictures from the player's own disc for the LiveArea slots (icon0, bg, startup, pic0).

Model A: nothing game-derived is shipped. The game pack carries only facts (`[livearea_art]`: which disc files hold
texture dictionaries, their category, the size a full-screen picture is shown at, suggested picture + crop box per
slot). On the player's PC the converter reads those files from the player's own disc image, decodes them
(ps2tex.py, pure Python) and writes PNG files into the player's own cache folder
(%LOCALAPPDATA%/PS2RC-Vita/disc_art/<key>/). The window shows them as a gallery; the chosen picture goes through a crop
box into the slot's 8-bit palette PNG. On by default: the suggested pictures go into the slots the player left empty;
the window's checkbox or --no-disc-art keeps the converter's own look.

Pack facts:
    [livearea_art]
    min_side = 128
    sources = [["DIR/FILE.EXT", "loading", 640, 480], ["DIR/MENU.EXT", "background", 0, 0]]   # 0, 0 = as stored
    [livearea_art.suggest]
    bg = ["picture name"]                       # centred box of the slot's aspect
    icon0 = ["picture name", x0, y0, x1, y1]    # box in the written picture's pixels

Crop boxes (default_box / clamp_box) are copied from the PS2RC 0.2.1 converter (ps2rc/xmb/picture.py, same owner).
"""
import hashlib
import json
import os

from . import ps2tex

VERSION = 1
CATEGORIES = ("loading", "title", "background", "logo", "other")
INDEX = "index.json"
SLOT_SIZES = {"icon0": (128, 128), "bg": (840, 500), "startup": (280, 158), "pic0": (960, 544)}


class ArtError(Exception):
    pass


class Art:
    def __init__(self, name, category, path, width, height, source=""):
        self.name, self.category, self.path, self.width, self.height, self.source = (
            name, category, path, int(width), int(height), source)

    def to_dict(self):
        return dict(self.__dict__)

    def __repr__(self):
        return "Art(%s, %s, %dx%d)" % (self.name, self.category, self.width, self.height)


# ---------------------------------------------------------------------------------------------------- pack facts
def facts(vp):
    """the pack's [livearea_art] table (vp: a loaded Vita pack dict) or None"""
    f = (vp or {}).get("livearea_art")
    return f if isinstance(f, dict) and f.get("sources") else None


def available(vp):
    return facts(vp) is not None


def _sources(f):
    out = []
    for row in f["sources"]:
        path, cat = str(row[0]), str(row[1])
        w, h = (int(row[2]), int(row[3])) if len(row) >= 4 else (0, 0)
        if cat not in CATEGORIES:
            raise ArtError("livearea_art: unknown category %r" % cat)
        out.append((path, cat, (w, h) if w and h else None))
    return out


def cache_key(source, f):
    """cache folder name: the disc file (path, size, time), the facts and this code"""
    st = os.stat(source)
    h = hashlib.sha256(("%s|%d|%d|%d|" % (os.path.abspath(source), st.st_size, int(st.st_mtime), VERSION)).encode())
    h.update(json.dumps(f, sort_keys=True, default=str).encode())
    for p in (__file__, ps2tex.__file__):
        with open(p, "rb") as fh:
            h.update(fh.read())
    return h.hexdigest()[:16]


# ---------------------------------------------------------------------------------------------------- pictures
def _safe(s):
    return "".join(c if c.isalnum() or c in "-_" else "_" for c in s)


def _save(path, w, h, rgba, size):
    """RGBA bytes -> PNG (scaled to `size` when given; opaque pictures written without alpha) -> (width, height)"""
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QImage
    img = QImage(rgba, w, h, 4 * w, QImage.Format_RGBA8888).copy()
    if size and (w, h) != tuple(size):
        img = img.scaled(size[0], size[1], Qt.IgnoreAspectRatio, Qt.SmoothTransformation)
    if min(rgba[3::4]) == 255:
        img = img.convertToFormat(QImage.Format_RGB888)
    if not img.save(path, "PNG"):
        raise ArtError("cannot write %s" % path)
    return img.width(), img.height()


def _read_disc(disc, f, out_dir, log, on_item, cancel):
    min_side = int(f.get("min_side", 128))
    arts, seen = [], set()
    for path, cat, size in _sources(f):
        if cancel():
            break
        df = disc.find(path)
        if df is None:
            log("pictures: %s is not on this disc" % path)
            continue
        try:
            texs = ps2tex.parse(disc.read(df))
        except (ValueError, IndexError) as e:
            log("pictures: %s not readable (%s)" % (path, e))
            continue
        for t in texs:
            if cancel():
                break
            if max(t.width, t.height) < min_side:
                continue
            try:
                w, h, rgba = ps2tex.decode(t)
            except (ValueError, IndexError) as e:
                log("pictures: %s/%s not decodable (%s)" % (path, t.name, e))
                continue
            name = t.name or "picture"
            if name in seen:
                name = "%s (%s)" % (name, os.path.basename(path))
            seen.add(name)
            out = os.path.join(out_dir, "%s.png" % _safe(name))
            ww, hh = _save(out, w, h, rgba, size)
            a = Art(name, cat, out, ww, hh, os.path.basename(path))
            arts.append(a)
            if on_item:
                on_item(a)
    return arts


def extract(source, cache_root, vp, log=None, on_item=None, cancel=None):
    """decode the pack's pictures from the disc image / folder `source` into cache_root/<key>/ (cached) -> [Art].
    on_item(art) is called for each picture as soon as it is ready; cancel() -> True stops early (not cached then)."""
    say = log or (lambda t: None)
    stop = cancel or (lambda: False)
    f = facts(vp)
    if f is None:
        return []
    d = os.path.join(cache_root, cache_key(source, f))
    idx = os.path.join(d, INDEX)
    if os.path.isfile(idx):
        try:
            with open(idx, encoding="utf-8") as fh:
                arts = [Art(**r) for r in json.load(fh)]
            if all(os.path.isfile(a.path) for a in arts):
                for a in arts:
                    if on_item:
                        on_item(a)
                return arts
        except (OSError, ValueError, TypeError):
            pass
    from ps2rc.convert import disc as discmod
    try:
        disc = discmod.open_disc(source)
    except discmod.DiscError as e:
        raise ArtError("cannot read the disc image: %s" % e)
    os.makedirs(d, exist_ok=True)
    try:
        arts = _read_disc(disc, f, d, say, on_item, stop)
    finally:
        disc.close()
    if stop():
        return arts
    with open(idx + ".tmp", "w", encoding="utf-8") as fh:
        json.dump([a.to_dict() for a in arts], fh, indent=1)
    os.replace(idx + ".tmp", idx)
    return arts


def suggest(arts, vp):
    """the pack's suggested picture per slot -> {slot: (Art, crop box or None)}"""
    f = facts(vp) or {}
    by_name = {a.name: a for a in arts}
    out = {}
    for slot, v in (f.get("suggest") or {}).items():
        if slot not in SLOT_SIZES or not v:
            continue
        a = by_name.get(str(v[0]))
        if a is None:
            continue
        box = [int(x) for x in v[1:5]] if len(v) >= 5 else None
        out[slot] = (a, list(clamp_box(box, a.width, a.height, *SLOT_SIZES[slot])) if box else None)
    full = [a for a in arts if a.category in ("loading", "title")]
    for slot in ("bg", "icon0", "startup"):
        if slot not in out and full:
            out[slot] = (full[0], None)
    return out


# ---------------------------------------------------------------------------------------------------- slot PNGs
def render_slot(src, slot, dst, crop=True, box=None):
    """any picture Qt can read -> the slot's size, 8-bit palette PNG (LiveArea) -> dst; raises ValueError.
    box = (x0, y0, x1, y1) in the picture's pixels (the slot's aspect): only that part is used; without a box the
    whole picture is cropped to fill (crop) or fitted on black"""
    from PySide6.QtCore import QRect, Qt
    from PySide6.QtGui import QColor, QImage, QPainter
    from . import package
    img = QImage(src)
    if img.isNull():
        raise ValueError(os.path.basename(src))
    if box:
        x0, y0, x1, y1 = (int(v) for v in box)
        img = img.copy(QRect(x0, y0, max(1, x1 - x0), max(1, y1 - y0)))
    w, h = package.SIZES[slot]
    mode = Qt.KeepAspectRatioByExpanding if crop else Qt.KeepAspectRatio
    s = img.scaled(w, h, mode, Qt.SmoothTransformation)
    canvas = QImage(w, h, QImage.Format_RGB32)
    canvas.fill(QColor(0, 0, 0))
    p = QPainter(canvas)
    p.drawImage((w - s.width()) // 2, (h - s.height()) // 2, s)
    p.end()
    ind = canvas.convertToFormat(QImage.Format_Indexed8, Qt.ThresholdDither | Qt.PreferDither)
    if not ind.save(dst, "PNG"):
        raise ValueError("cannot write %s" % dst)
    package.check_png(dst, slot)
    return dst


def suggested_slots(source, vp, cache_root, out_dir, skip=(), log=None):
    """command line: the pack's suggested pictures of the player's disc -> {slot: PNG in out_dir} (slots in skip are
    left alone)"""
    arts = extract(source, cache_root, vp, log)
    os.makedirs(out_dir, exist_ok=True)
    out = {}
    for slot, (a, box) in sorted(suggest(arts, vp).items()):
        if slot in skip:
            continue
        out[slot] = render_slot(a.path, slot, os.path.join(out_dir, slot + ".png"), True, box)
        if log:
            log("LiveArea %s: %s from your disc, box %s" % (slot, a.name, box))
    return out


# ---------------------------------------------------------------------------------------------------- crop boxes
def default_box(src_w, src_h, out_w, out_h):
    """largest centred box with the out_w:out_h aspect inside the source"""
    if src_w * out_h >= src_h * out_w:          # source wider than the target: cut left/right
        bw, bh = src_h * out_w / out_h, src_h
    else:
        bw, bh = src_w, src_w * out_h / out_w
    x0, y0 = (src_w - bw) / 2.0, (src_h - bh) / 2.0
    return (round(x0), round(y0), round(x0 + bw), round(y0 + bh))


def clamp_box(box, src_w, src_h, out_w, out_h, min_w=8):
    """keep the aspect, stay inside the source, at least min_w px wide. -> int box"""
    x0, y0, x1, y1 = (float(v) for v in box)
    w = max(min_w, min(x1 - x0, src_w, src_h * out_w / out_h))
    h = w * out_h / out_w
    cx, cy = (x0 + x1) / 2.0, (y0 + y1) / 2.0
    x0 = min(max(0.0, cx - w / 2), src_w - w)
    y0 = min(max(0.0, cy - h / 2), src_h - h)
    return (round(x0), round(y0), round(x0 + w), round(y0 + h))
