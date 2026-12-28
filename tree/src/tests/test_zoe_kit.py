"""zoe.py: what it says without a usable disc; the pack file has to be readable by Python 3.11."""
import os
import re
import subprocess
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..")
PACK = os.path.join(ROOT, "tree", "src", "games", "SLES-50111_v1.00", "pack.toml")


def kit(tmp_path, *a):
    r = subprocess.run([sys.executable, os.path.join(ROOT, "zoe.py"), *a, "--out", str(tmp_path / "out")], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def ffmpeg(tmp_path):                                    # one that claims to have libx264
    p = tmp_path / "ffmpeg"
    p.write_text("#!/bin/sh\necho ' V..... libx264 '\n")
    p.chmod(0o755)
    return "--ffmpeg", str(p)


def test_no_such_file(tmp_path):
    rc, said = kit(tmp_path, "data", str(tmp_path / "none.iso"), *ffmpeg(tmp_path))
    assert rc == 1 and "no such file" in said and "Traceback" not in said


def test_not_a_disc(tmp_path):
    (tmp_path / "x.iso").write_bytes(bytes(100000))
    rc, said = kit(tmp_path, "data", str(tmp_path / "x.iso"), *ffmpeg(tmp_path))
    assert rc == 1 and "not a disc image" in said and "Traceback" not in said


def test_ffmpeg_without_libx264(tmp_path):
    rc, said = kit(tmp_path, "data", "x.iso", "--ffmpeg", "/bin/true")
    assert rc == 1 and "libx264" in said


def test_pack_has_no_inline_table_over_several_lines():  # TOML 1.1: Python 3.15 reads it, 3.11 to 3.14 do not
    for line in open(PACK):
        line = re.sub(r'"[^"]*"|\'[^\']*\'|#.*', "", line)
        assert line.count("{") == line.count("}"), line
