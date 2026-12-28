#!/usr/bin/env python3
"""cut.py - ZOE.DAT without the movie pictures of the PS2.

    python cut.py ZOE.DAT MOVIES_DIR OUT

movies.py made files of their own for the Vita's decoder from them; the game still reads the voices, subtitles and cutscene
data between them, and of the pictures only the first 16 KB of a movie and the marks where each picture begins, and where the
last ends. All other bytes of them are left out. src/zoe_cut.c describes the file and puts zeros in their place.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import movies  # noqa: E402

MAGIC = b"ZOECUT1\0"
MARKS = b"\0\0\1\0", b"\0\0\1\xb7"


def marks(v):
    """where a picture begins or the movie ends"""
    out = []
    for m in MARKS:
        i = v.find(m)
        while i >= 0:
            out.append(i)
            i = v.find(m, i + 1)
    return sorted(out)


def gaps(d):
    """(offset, bytes) of a .pss that can go"""
    where = list(movies.payloads(d))
    v = bytearray(b"".join(d[a:b] for a, b in where))
    if not v:
        return []
    head, end = min(len(v), movies.KEY_BYTES), marks(v)
    while head < len(v) and v[head - 1] == 1:            # with zeros after it, it could look like a mark
        head += 1
    keep = [(0, head)]
    keep += [(i, i + 4) for i in end if i + 4 > head]
    out, k, base = [], 0, 0
    for a, b in where:                                   # both in the order of the file
        at, stop = base, base + b - a
        while at < stop:
            while k < len(keep) and keep[k][1] <= at:
                k += 1
            begin, over = keep[k] if k < len(keep) else (stop, stop)
            if begin > at:
                to = min(begin, stop)
                out.append((a + at - base, to - at))
                v[at:to] = bytes(to - at)
                at = to
            else:
                at = min(over, stop)
        base = stop
    if marks(v) != end:
        raise ValueError("the zeros look like a picture's beginning")
    return out


def pairs(holes, size):
    """the gaps of the whole file as (bytes there, bytes not there), 16 bits each"""
    at = 0
    for a, n in [*holes, (size, 0)]:
        if a < at or a + n > size:
            raise ValueError("two files of ZOE.DAT lie over each other")
        there = a - at
        while there > 65535:
            yield 65535, 0
            there -= 65535
        yield there, min(n, 65535)
        left = n - min(n, 65535)
        while left:
            yield 0, min(left, 65535)
            left -= min(left, 65535)
        at = a + n


def size_of_whole(path):
    """what a cut file stands for, or None if it is not a complete one"""
    try:
        with open(path, "rb") as f:
            h = f.read(24)
        full, data, kept, _ = struct.unpack("<4I", h[8:])
        return full if h[:8] == MAGIC and os.path.getsize(path) == data + kept else None
    except (OSError, struct.error):
        return None


def cut(f, size, movies_dir, to):
    """f: ZOE.DAT, open for reading, `size` bytes"""
    holes, seen = [], set()
    for name, at, n in movies.files(f):
        if not name.endswith(".pss") or at in seen:
            continue
        seen.add(at)
        f.seek(at)
        d = f.read(n)
        v = movies.video(d)
        if not v:
            continue
        if not os.path.exists(os.path.join(movies_dir, movies.key(v) + ".zmv")):
            raise ValueError("%s: its movie was not converted, so it has to stay" % name)
        holes += [(at + a, b) for a, b in gaps(d)]
    holes.sort()
    table = [x for p in pairs(holes, size) for x in p]
    table = struct.pack("<%dH" % len(table), *table)
    data, kept = (24 + len(table) + 2047) // 2048 * 2048, size - sum(n for _, n in holes)
    with open(to + ".part", "wb") as o:
        o.write((MAGIC + struct.pack("<4I", size, data, kept, len(table) // 4) + table).ljust(data, b"\0"))
        at = 0
        for a, n in [*holes, (size, 0)]:
            f.seek(at)
            left = a - at
            while left:
                b = f.read(min(left, 4 << 20))
                if not b:
                    raise ValueError("ZOE.DAT ends too early")
                o.write(b)
                left -= len(b)
            at = a + n
    os.replace(to + ".part", to)
    return len(holes), data + kept


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as dat:
        print("%d gaps, %d bytes left" % cut(dat, os.path.getsize(sys.argv[1]), sys.argv[2], sys.argv[3]))
