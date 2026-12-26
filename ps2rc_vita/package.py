"""The VPK: param.sfo (vita-mksfoex) + eboot.bin + LiveArea (icon0 128x128, bg 840x500, startup 280x158, template.xml)
packed by vita-pack-vpk. The default pictures are drawn here (own procedural art, no game graphics) and written as
8-bit indexed PNGs (LiveArea pictures are commonly required to be palette PNGs - I, to confirm on the device)."""
import os
import struct
import zlib

from . import toolchain as tcm

SIZES = {"icon0": (128, 128), "bg": (840, 500), "startup": (280, 158), "pic0": (960, 544)}
MEMBERS = {"icon0": "sce_sys/icon0.png", "bg": "sce_sys/livearea/contents/bg.png",
           "startup": "sce_sys/livearea/contents/startup.png", "pic0": "sce_sys/pic0.png",
           "template": "sce_sys/livearea/contents/template.xml"}
TEMPLATE = """<?xml version="1.0" encoding="utf-8"?>
<livearea style="a1" format-ver="01.00" content-rev="1">
  <livearea-background>
    <image>bg.png</image>
  </livearea-background>
  <gate>
    <startup-image>startup.png</startup-image>
  </gate>
</livearea>
"""


class PackageError(Exception):
    pass


# --- indexed PNG -----------------------------------------------------------------------------------------------------
def _chunk(t, data):
    return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)


def png8(path, w, h, palette, pixels):
    """palette: [(r,g,b)] <= 256; pixels: bytes of w*h indices"""
    raw = b"".join(b"\0" + pixels[y * w:(y + 1) * w] for y in range(h))
    data = b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 3, 0, 0, 0)) + \
        _chunk(b"PLTE", b"".join(bytes(c) for c in palette)) + _chunk(b"IDAT", zlib.compress(raw, 9)) + \
        _chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(data)


# --- default art: a dark-blue gradient, a white "PS2RC" mark drawn from a 5x7 pixel font ----------------------------
FONT = {"P": ["1110", "1001", "1001", "1110", "1000", "1000", "1000"],
        "S": ["0111", "1000", "1000", "0110", "0001", "0001", "1110"],
        "2": ["0110", "1001", "0001", "0010", "0100", "1000", "1111"],
        "R": ["1110", "1001", "1001", "1110", "1010", "1001", "1001"],
        "C": ["0111", "1000", "1000", "1000", "1000", "1000", "0111"],
        "V": ["1001", "1001", "1001", "1001", "1001", "0110", "0110"],
        "I": ["111", "010", "010", "010", "010", "010", "111"],
        "T": ["11111", "00100", "00100", "00100", "00100", "00100", "00100"],
        "A": ["0110", "1001", "1001", "1111", "1001", "1001", "1001"],
        "-": ["000", "000", "000", "111", "000", "000", "000"],
        " ": ["00", "00", "00", "00", "00", "00", "00"]}
GRAD = 64                                       # palette 0..63 gradient, 255 = white, 254 = accent


def _palette():
    pal = [(8 + i // 4, 16 + i // 2, 48 + i) for i in range(GRAD)]
    pal += [(0, 0, 0)] * (254 - GRAD)
    pal += [(64, 160, 255), (255, 255, 255)]
    return pal


def _draw_text(px, w, h, text, scale, color, cy):
    cols = sum(len(FONT[c][0]) + 1 for c in text) - 1
    x0 = (w - cols * scale) // 2
    y0 = cy - 7 * scale // 2
    x = x0
    for c in text:
        g = FONT[c]
        for gy, row in enumerate(g):
            for gx, bit in enumerate(row):
                if bit == "1":
                    for yy in range(scale):
                        y = y0 + gy * scale + yy
                        if 0 <= y < h:
                            s = y * w + x + gx * scale
                            px[s:s + scale] = bytes([color]) * scale
        x += (len(g[0]) + 1) * scale


def default_art(slot, path):
    w, h = SIZES[slot]
    px = bytearray(w * h)
    for y in range(h):
        px[y * w:(y + 1) * w] = bytes([min(GRAD - 1, y * GRAD // h)]) * w
    if slot == "icon0":
        _draw_text(px, w, h, "PS2RC", 4, 255, h // 2 - 12)
        _draw_text(px, w, h, "VITA", 3, 254, h // 2 + 22)
    elif slot == "bg":
        _draw_text(px, w, h, "PS2RC-VITA", 8, 255, h * 3 // 10)    # above the LiveArea start gate
    elif slot == "startup":
        _draw_text(px, w, h, "START", 6, 255, h // 2)
    else:
        _draw_text(px, w, h, "PS2RC-VITA", 10, 255, h // 2)
    png8(path, w, h, _palette(), bytes(px))


def check_png(path, slot):
    with open(path, "rb") as f:
        d = f.read(33)
    if d[:8] != b"\x89PNG\r\n\x1a\n" or d[12:16] != b"IHDR":
        raise PackageError("%s: not a PNG" % path)
    w, h, depth, ctype = struct.unpack(">IIBB", d[16:26])
    if (w, h) != SIZES[slot]:
        raise PackageError("%s: %dx%d, LiveArea %s needs %dx%d" % (path, w, h, slot, *SIZES[slot]))
    if ctype != 3 or depth != 8:
        raise PackageError("%s: not an 8-bit palette PNG (type %d, depth %d)" % (path, ctype, depth))


# --- SFO + VPK ---------------------------------------------------------------------------------------------------------
def title_ok(t, limit=127):
    b = t.encode("utf-8")
    return 0 < len(b) <= limit and not any(ord(c) < 32 for c in t)


def build_vpk(sdk, eboot, app, assets, out_vpk, workdir, log):
    """app: [app] table (+ title override); assets: {slot: png path or None (default art)} -> member list"""
    os.makedirs(workdir, exist_ok=True)
    title, stitle = app["title"], app.get("stitle") or app["title"][:51]
    if not title_ok(title) or not title_ok(stitle, 51):
        raise PackageError("title %r / short title %r: 1-127 / 1-51 UTF-8 bytes, no control characters"
                           % (title, stitle))
    sfo = os.path.join(workdir, "param.sfo")
    argv = [sdk.tool("vita-mksfoex"), "-s", "APP_VER=%s" % app["app_ver"], "-s", "CATEGORY=%s" % app["category"],
            "-s", "CONTENT_ID=%s" % app["content_id"], "-s", "STITLE=%s" % stitle, "-s",
            "TITLE_ID=%s" % app["title_id"], "-s", "VERSION=%s" % app["version"], title, sfo]
    if tcm.run(argv, workdir, log):
        raise PackageError("vita-mksfoex failed (see %s)" % log)
    files = []
    for slot in ("icon0", "bg", "startup", "pic0"):
        src = assets.get(slot)
        if src is None:
            if slot == "pic0":
                continue
            src = os.path.join(workdir, slot + ".png")
            default_art(slot, src)
        check_png(src, slot)
        files.append((src, MEMBERS[slot]))
    tpl = assets.get("template")
    if tpl is None:
        tpl = os.path.join(workdir, "template.xml")
        with open(tpl, "w", encoding="utf-8", newline="\n") as f:
            f.write(TEMPLATE)
    files.append((tpl, MEMBERS["template"]))
    if os.path.exists(out_vpk):
        os.remove(out_vpk)
    argv = [sdk.tool("vita-pack-vpk"), "-s", sfo, "-b", eboot]
    for src, mem in files:
        argv += ["-a", "%s=%s" % (src, mem)]
    argv.append(out_vpk)
    if tcm.run(argv, workdir, log):
        raise PackageError("vita-pack-vpk failed (see %s)" % log)
    return [("sce_sys/param.sfo", sfo), ("eboot.bin", eboot)] + [(m, s) for s, m in files]
