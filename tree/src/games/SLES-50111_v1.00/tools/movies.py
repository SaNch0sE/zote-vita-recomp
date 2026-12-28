#!/usr/bin/env python3
"""movies.py - the game's movies for the Vita's video decoder.

    python movies.py ZOE.DAT OUT_DIR [--ffmpeg PATH] [--crf 18] [--only NAME]

The .pss files of ZOE.DAT carry MPEG-2 video next to voices, subtitles and cutscene data. Only the video is converted, to
H.264; the game goes on reading the rest from ZOE.DAT, which cut.py then makes shorter. One file per movie, named after its first 16 KB of
video (src/zoe_movie.c recognises it by them; several movies share their first 4 KB). Needs an ffmpeg with libx264 (for
example the one of the Python package imageio-ffmpeg).

File: "ZMV1", width, height, pictures, bytes of the largest unit, then `pictures` sizes, then the units, one per picture
in the order they are shown (no B pictures).
"""
import argparse
import os
import struct
import subprocess
import sys

KEY_BYTES = 16384


def files(f):
    """ZOE.DAT's directory -> (name, offset, bytes)"""
    def entry(o):
        f.seek(o)
        b = f.read(32)
        return struct.unpack("<6I", b[8:])

    def walk(o):
        dirs, at, _, n, first, _ = entry(o)[0], entry(o)[1], 0, entry(o)[2], entry(o)[3], 0
        if dirs:
            for i in range(dirs):
                yield from walk(at + 32 * i)
            return
        for i in range(n):
            f.seek(first * 2048 + 32 * i)
            b = f.read(32)
            if b[0]:
                lsn, size = struct.unpack("<2I", b[16:24])
                yield b[:16].split(b"\0")[0].decode("latin1"), lsn * 2048, size
    yield from walk(0)


def payloads(d):
    """(begin, end) of each piece of MPEG-2 video in a program stream"""
    i = 0
    while i + 6 <= len(d) and d[i:i + 3] == b"\0\0\1" and d[i + 3] != 0xB9:
        if d[i + 3] == 0xBA:
            i += 14 + (d[i + 13] & 7)
            continue
        n = d[i + 4] << 8 | d[i + 5]
        if d[i + 3] == 0xE0:
            yield i + 9 + d[i + 8], min(i + 6 + n, len(d))
        i += 6 + n


def video(d):
    """the MPEG-2 video of a program stream"""
    return b"".join(d[a:b] for a, b in payloads(d))


def key(v):
    h = 0xCBF29CE484222325
    for b in v[:KEY_BYTES]:
        h = (h ^ b) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return "%016x" % h


def units(h264):
    """one piece per picture: each starts with an access unit delimiter"""
    at, i = [], h264.find(b"\0\0\0\1\x09")
    while i >= 0:
        at.append(i)
        i = h264.find(b"\0\0\0\1\x09", i + 5)
    return [h264[a:b] for a, b in zip(at, at[1:] + [len(h264)])]


def convert(v, ffmpeg, crf):
    w, h = v[4] << 4 | v[5] >> 4, (v[5] & 15) << 8 | v[6]
    r = subprocess.run([ffmpeg, "-v", "error", "-f", "mpegvideo", "-i", "-", "-an", "-fps_mode", "passthrough", "-c:v", "libx264", "-preset", "slow",
                        "-crf", str(crf), "-profile:v", "high", "-level", "3.1", "-pix_fmt", "yuv420p", "-bf", "0", "-refs", "3", "-g", "250",
                        "-maxrate", "6M", "-bufsize", "6M", "-x264-params", "aud=1:repeat-headers=1:slices=1", "-f", "h264", "-"],
                       input=v, stdout=subprocess.PIPE, check=True)
    return w, h, units(r.stdout)


def make(f, out, ffmpeg="ffmpeg", crf=18, only=None):
    """f: ZOE.DAT, open for reading"""
    os.makedirs(out, exist_ok=True)
    done, total = {}, 0
    for name, at, size in files(f):
        if not name.endswith(".pss") or (only and only not in name):
            continue
        f.seek(at)
        v = video(f.read(size))
        if not v:
            continue
        k = key(v)
        if k in done:
            if done[k] != v:
                sys.exit("%s: another movie begins with the same %d bytes" % (name, KEY_BYTES))
            continue
        done[k] = v
        to = os.path.join(out, k + ".zmv")
        if os.path.exists(to):
            continue
        pictures = v.count(b"\0\0\1\0")
        w, h, u = convert(v, ffmpeg, crf)
        if len(u) != pictures:
            sys.exit("%s: %d pictures became %d" % (name, pictures, len(u)))
        with open(to + ".part", "wb") as o:
            o.write(b"ZMV1" + struct.pack("<4I", w, h, len(u), max(map(len, u))) + struct.pack("<%dI" % len(u), *map(len, u)))
            o.writelines(u)
        os.replace(to + ".part", to)
        total += os.path.getsize(to)
        print("%s: %s.zmv, %dx%d, %d pictures, %.1f MB (was %.1f)" % (name, k, w, h, len(u), os.path.getsize(to) / 1e6, len(v) / 1e6), flush=True)
    print("%d movies, %.0f MB written" % (len(done), total / 1e6))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("dat")
    p.add_argument("out")
    p.add_argument("--ffmpeg", default="ffmpeg")
    p.add_argument("--crf", type=int, default=18)
    p.add_argument("--only", help="movies whose name contains this")
    a = p.parse_args()
    with open(a.dat, "rb") as f:
        make(f, a.out, a.ffmpeg, a.crf, a.only)


if __name__ == "__main__":
    main()
