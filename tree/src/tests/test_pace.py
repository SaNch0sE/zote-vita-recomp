"""vita/bare/pace.h: the game's clock must not lose the time of late frames, or it holds voices back (100 ms)."""
import os
import subprocess

TREE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROGRAM = r"""
#include <stdio.h>
#include "pace.h"
/* stdin: what each frame's work takes, us. Out: per frame, how far real time is ahead of the game's when its next frame starts */
int main(void)
{
    Pace p = {0};
    long long now = 5000000, first = 0, game = 0, work;
    while (scanf("%lld", &work) == 1) {
        now += work;
        game += 20000;
        now += pace_wait(&p, now, game);
        if (!first) first = now - game;
        printf("%lld %lld\n", now - game - first, (long long)pace_late(&p, now, game));
    }
    return 0;
}
"""


def both(tmp_path, work):
    c, exe = tmp_path / "p.c", tmp_path / "p"
    c.write_text(PROGRAM)
    subprocess.run(["gcc", "-Wall", "-Werror", "-I", os.path.join(TREE, "vita", "bare"), str(c), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], input="\n".join(map(str, work)), stdout=subprocess.PIPE, text=True, check=True).stdout
    return [tuple(map(int, x.split())) for x in out.splitlines()]


def lag(tmp_path, work):
    return [x[0] for x in both(tmp_path, work)]


def test_never_early(tmp_path):
    assert lag(tmp_path, [14000] * 100) == [0] * 100


def test_small_losses_do_not_add_up(tmp_path):
    """a cutscene: 14 ms of work, every 25th frame 45 ms. Losing 5 ms each time would be 200 ms after 1,000 frames"""
    got = lag(tmp_path, [14000] + ([14000] * 24 + [45000]) * 40)
    assert max(got) < 50000 and got[-2] == 0


def test_a_long_frame_is_made_up(tmp_path):
    got = lag(tmp_path, [14000] * 10 + [113000] + [14000] * 30)
    assert got[10] == 93000 and got[-1] == 0


def test_loading_starts_the_clock_anew(tmp_path):
    """no rush afterwards: the frames go on at their usual pace"""
    got = lag(tmp_path, [14000] * 10 + [2000000] + [14000] * 10)
    assert got[-1] == got[10] == 1980000


def test_late_is_what_is_left_to_make_up(tmp_path):
    """the pack leaves pictures out by this: nothing in step, nothing after a stop that starts the clock anew"""
    assert [x[1] for x in both(tmp_path, [14000] * 10)] == [0] * 10
    assert [x[1] for x in both(tmp_path, [14000] * 3 + [35000] * 3 + [14000])][3:] == [15000, 30000, 45000, 39000]
    assert both(tmp_path, [14000] * 10 + [2000000])[-1][1] == 0
