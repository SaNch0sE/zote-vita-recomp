"""tools/cut.py and src/zoe_cut.c: the game reads what was on the disc, but for the movie pictures, which are zeros."""
import os
import random
import struct
import subprocess
import sys

import pytest

GAME = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "games", "SLES-50111_v1.00")
sys.path.insert(0, os.path.join(GAME, "tools"))
import cut  # noqa: E402
import movies  # noqa: E402

PACK = b"\0\0\1\xba" + b"\x44" + bytes(8) + b"\xf8"
HLE = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
int64_t hle_plat_pread(int h, uint64_t off, void *dst, uint32_t n);
int64_t hle_plat_size(int h);
"""
MAIN = r"""
#include <stdlib.h>
#include <unistd.h>
#include "hle.h"
int64_t hle_pack_disc_pread(int h, const char *rel, uint64_t off, void *dst, uint32_t n);
int64_t hle_plat_pread(int h, uint64_t off, void *dst, uint32_t n) { return pread(h, dst, n, (off_t)off); }
int64_t hle_plat_size(int h) { return lseek(h, 0, SEEK_END); }
/* stdin: the file. arguments: name, then offset and bytes of each read. Out: what came back, or "broken" */
int main(int argc, char **argv)
{
    for (int i = 2; i + 1 < argc; i += 2) {
        uint32_t n = (uint32_t)strtoul(argv[i + 1], 0, 0);
        uint8_t *b = malloc(n + 1);
        b[n] = 0xA5;
        int64_t r = hle_pack_disc_pread(0, argv[1], strtoull(argv[i], 0, 0), b, n);
        if (r < 0) { printf("broken"); return 0; }
        if (b[n] != 0xA5) return 3;
        fwrite(b, 1, (size_t)r, stdout);
        free(b);
    }
    return 0;
}
"""


@pytest.fixture(scope="module")
def reader(tmp_path_factory):
    d = tmp_path_factory.mktemp("reader")
    (d / "hle.h").write_text(HLE)
    (d / "main.c").write_text(MAIN)
    subprocess.run(["gcc", "-Wall", "-Werror", "-g", "-I", str(d), str(d / "main.c"),
                    os.path.join(GAME, "src", "zoe_cut.c"), "-o", str(d / "r")], check=True)

    def read(path, *at, name="ZOE.DAT"):
        with open(path, "rb") as f:
            return subprocess.run([str(d / "r"), name, *map(str, at)], stdin=f, stdout=subprocess.PIPE, check=True).stdout
    return read


def pes(stream, data):
    return b"\0\0\1" + bytes([stream]) + struct.pack(">H", 3 + len(data)) + b"\x80\0\0" + data


def movie(rnd, size):
    """noise with a mark now and then, some of them over the border of two packets; between them, voices"""
    v = bytearray(rnd.choice(b"\2\3\4\x80\xff") for _ in range(size))
    for i in range(0, size - 4, 997):
        v[i:i + 4] = rnd.choice((b"\0\0\1\0", b"\0\0\1\xb3", b"\0\0\1\1"))
    v[-4:] = b"\0\0\1\xb7"
    out, i = b"", 0
    while i < size:
        n = rnd.randrange(1, 4000)
        out += (PACK if rnd.random() < .3 else b"") + pes(0xE0, bytes(v[i:i + n])) + pes(0xBD, b"voice" * rnd.randrange(300))
        i += n
    return out + b"\0\0\1\xb9"


def dat(files):
    """a ZOE.DAT with one folder"""
    lsn, table, body = 2, b"", b""
    for name, d in files:
        table += name.encode().ljust(16, b"\0") + struct.pack("<2I", lsn, len(d)) + bytes(8)
        d = d.ljust((len(d) + 2047) // 2048 * 2048, b"\x55")
        body += d
        lsn += len(d) // 2048
    root = bytes(8) + struct.pack("<6I", 0, 0, len(files), 1, 0, 0)
    return root.ljust(2048, b"\0") + table.ljust(2048, b"\0") + body


@pytest.fixture
def made(tmp_path):
    rnd = random.Random(5)
    m = movie(rnd, 90000)
    whole = dat([("a.pak", rnd.randbytes(200000)), ("m.pss", m), ("v.pss", PACK + pes(0xBD, b"only a voice")), ("z.bin", rnd.randbytes(70000))])
    (tmp_path / "whole").write_bytes(whole)
    (tmp_path / (movies.key(movies.video(m)) + ".zmv")).write_bytes(b"")
    with open(tmp_path / "whole", "rb") as f:
        cut.cut(f, len(whole), str(tmp_path), str(tmp_path / "ZOE.DAT"))
    want = bytearray(whole)
    at = whole.index(m)
    for a, n in cut.gaps(m):
        want[at + a:at + a + n] = bytes(n)
    return tmp_path, whole, bytes(want), m


def test_every_read_gives_the_right_bytes(made, reader):
    d, whole, want, _ = made
    assert os.path.getsize(d / "ZOE.DAT") < len(whole) - 60000
    assert reader(d / "ZOE.DAT", 0, len(whole)) == want
    rnd = random.Random(6)
    at = [(rnd.randrange(len(want)), rnd.choice((1, 7, 2048, 65536))) for _ in range(400)] + [(len(want) - 5, 100), (len(want), 10)]
    assert reader(d / "ZOE.DAT", *[x for p in at for x in p]) == b"".join(want[a:a + n] for a, n in at)


def test_only_pictures_are_gone_and_their_marks_stay(made):
    _, whole, want, m = made
    new = want[whole.index(m):][:len(m)]
    a, b = movies.video(m), movies.video(new)
    assert a != b and movies.key(a) == movies.key(b) and cut.marks(a) == cut.marks(b)
    for x, y in zip(movies.payloads(m), movies.payloads(new), strict=True):
        assert x == y
    inside = {i for p in movies.payloads(m) for i in range(*p)}
    assert all(m[i] == new[i] for i in range(len(m)) if i not in inside)


def test_the_discs_own_file_and_others_are_read_as_they_are(made, reader):
    d, whole, _, _ = made
    assert reader(d / "whole", 3, 5000) == whole[3:5003]
    assert reader(d / "ZOE.DAT", 0, 8, name="SYSTEM.CNF") == cut.MAGIC


def test_an_incomplete_file_is_noticed(made, reader):
    d, whole, _, _ = made
    assert cut.size_of_whole(d / "ZOE.DAT") == len(whole) and cut.size_of_whole(d / "whole") is None
    short = (d / "ZOE.DAT").read_bytes()[:-1]
    (d / "short").write_bytes(short)
    assert cut.size_of_whole(d / "short") is None and reader(d / "short", 0, 10) == b"broken"


def test_a_movie_that_was_not_converted_stays(made):
    d, whole, _, _ = made
    with open(d / "whole", "rb") as f, pytest.raises(ValueError, match="m.pss"):
        cut.cut(f, len(whole), str(d / "none"), str(d / "out"))
    assert not (d / "out").exists()
