"""games/SLES-50111_v1.00/tools/movies.py: the video out of a .pss, its name, and one unit per picture."""
import importlib.util
import os
import struct

PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "games", "SLES-50111_v1.00", "tools", "movies.py")
spec = importlib.util.spec_from_file_location("movies", PATH)
movies = importlib.util.module_from_spec(spec)
spec.loader.exec_module(movies)

PACK = b"\0\0\1\xba" + b"\x44" + bytes(8) + b"\xf8"      # no stuffing


def pes(stream, data, header=b""):
    body = b"\x80\x00" + bytes([len(header)]) + header + data
    return b"\0\0\1" + bytes([stream]) + struct.pack(">H", len(body)) + body


def test_only_the_video_is_taken():
    d = PACK + pes(0xBD, b"voice", b"\xff" * 5) + pes(0xE0, b"one ", b"\xff" * 5) + PACK + pes(0xE0, b"two") + b"\0\0\1\xb9" + pes(0xE0, b"no")
    assert movies.video(d) == b"one two"


def test_key_is_fnv1a_of_the_first_16_kb():
    assert movies.key(b"a") == "af63dc4c8601ec8c"
    same = b"x" * movies.KEY_BYTES
    assert movies.key(same + b"1") == movies.key(same + b"2") != movies.key(same[:-1] + b"y")


def test_units_begin_with_a_delimiter():
    a, b = b"\0\0\0\1\x09\x10" + b"\0\0\1\x65abc", b"\0\0\0\1\x09\x30" + b"\0\0\1\x41d"
    assert movies.units(a + b) == [a, b]
