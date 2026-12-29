"""docs/zoe/scripts/tour.py: what it makes of a log."""
import importlib.util
import os

PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "docs", "zoe", "scripts", "tour.py")
spec = importlib.util.spec_from_file_location("tour", PATH)
tour = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tour)

LOG = "PLACE 1 title play\nPLACE 10 fa2 play\nSTATE pass 501 vtime 1 data aa heap %s\nPLACE 20 fa2 scene\n%s\n"
END = "==== end of run: exit code 0 ===="


def run(tmp_path, name, heap="bb", end=END, light=200):
    d = tmp_path / name / "fa2"
    d.mkdir(parents=True)
    (d / "log").write_text(LOG % (heap, end))
    (d / "02499.ppm").write_bytes(b"P6\n40 10\n255\n" + bytes([light]) * 1200)
    return str(tmp_path / name)


def test_a_good_run(tmp_path):
    assert tour.look(run(tmp_path, "a"), "fa2")[0] == []


def test_what_is_wrong(tmp_path):
    assert "did not reach its end" in tour.look(run(tmp_path, "a", end=""), "fa2")[0]
    assert "1 of 1 pictures black" in tour.look(run(tmp_path, "b", light=0), "fa2")[0]
    assert tour.look(str(tmp_path), "ta1")[0] == ["no log"]
    half = "zd_gxm: a movie's halves at pass 3: drawn 1 of 3\n" * 2 + END
    assert tour.look(run(tmp_path, "c", end=half), "fa2")[0] == ["half of a movie missing in 2 frames or more"]


def test_marks_tell_a_change(tmp_path):
    a, b = run(tmp_path, "a"), run(tmp_path, "b", heap="cc")
    assert tour.marks(a, "fa2")[0] != tour.marks(b, "fa2")[0] and tour.marks(a, "fa2")[1] == tour.marks(b, "fa2")[1]


def test_speed_by_place(tmp_path):
    e = "EACH %d %d 0 0 0 0 0 %d\n"
    p = tmp_path / "log"
    p.write_text("PLACE 1 title play\nPLACE 10 fa2 play\nPLACE 13 fa2 scene\n" + e % (5, 9000, 900) + e % (10, 20000, 900) + e % (11, 20000, 5) + e % (12, 40000, 900) + e % (13, 20000, 900))
    assert tour.speed_of(str(p)) == {("fa2", "play"): [80, 3, 2, 1, 40], ("fa2", "scene"): [20, 1, 1, 0, 20]}

def test_black_screen_is_no_missing_picture(tmp_path):
    e = "EACH %d 20000 0 0 0 0 0 %d\n"
    p = tmp_path / "log"
    p.write_text("PLACE 1 fa2 play\n" + "".join(e % (i, 1 if 10 <= i < 20 or i == 30 else 900) for i in range(5, 40)))
    assert tour.speed_of(str(p)) == {("fa2", "play"): [700, 35, 34, 0, 20]}
