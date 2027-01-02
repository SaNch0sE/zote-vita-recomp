#!/usr/bin/env python3
"""Every place of the game, played by itself (--robot): does it run, is it the same as before, how fast is it.

    tour.py run OUT --data DIR --elf FILE --discmap FILE [--exe ps2rc_host] [--movies DIR] [--jobs 8] [PLACE...]
        the PC build in each place; a table, and in OUT a log and pictures of each
    tour.py compare OUT_BEFORE OUT_NOW
        which places are no longer the same (memory at every 500th pass, pictures)
    tour.py speed LOG...
        logs of a Vita made with --robot, --snd 1 and --each FROM-TO: pictures a second in each place, and all together
    tour.py args PLACE
        what to add to args.txt for that place

Places are the makers' own list in the script of `init` (docs/zoe/05-runtime.md)."""
import argparse
import concurrent.futures as cf
import hashlib
import os
import re
import subprocess
import sys

PLACES = {                                               # name: (routine in init.scx, passes, robot, what[, state of the story])
    "fa1": ("1ba4", 6000, 1, "Factory, garage: first fight"),
    "fa2": ("1b81", 6000, 1, "Factory 1"),
    "gl1": ("1bc7", 5000, 1, "the colony from above"),
    "ta1": ("1b42", 6000, 1, "Town 1, Tempest"),
    "ta2": ("1ae9", 6000, 1, "Town 1"),
    "tb1": ("1a9d", 6000, 1, "Town 2"),
    "ca1": ("1a36", 6000, 1, "City 1"),
    "ra1": ("19bf", 6000, 1, "Radar 1"),
    "rb1": ("193a", 6000, 1, "Radar 2"),
    "cb1": ("189b", 6000, 1, "City 2"),
    "fb1": ("17f4", 6000, 1, "Factory 2"),
    "tc1": ("1739", 6000, 1, "Town 3"),
    "pk1": ("1606", 6000, 1, "Park, boss"),
    "mt1": ("1557", 5000, 1, "Mountain"),
    "mt2": ("1542", 6000, 1, "Mountain, Nebula"),
    "st1": ("142b", 6000, 1, "Storage, boss"),
    "sh1": ("1416", 6000, 1, "Shaft, then the base"),
    "bs1": ("11c3", 6000, 1, "Base"),
    "vr1": ("11a0", 5000, 1, "training"),
    "ending": ("1145", 9000, 2, "the ending's scenes"),
    "rescue-ca": ("70", 6000, 1, "City 1, rescue"),
    "rescue-cb": ("249", 6000, 1, "City 2, rescue"),
    "rescue-tc": ("39c", 6000, 1, "Town 3, rescue"),
    "rescue-ta": ("4e9", 6000, 1, "Town 1, rescue"),
    "rescue-tb": ("58e", 6000, 1, "Town 2, rescue"),
    "s-fa1": ("1ba4", 7000, 2, "Factory, garage, with its scenes"),
    "s-fa2": ("1b81", 7000, 2, "Factory 1, with its scenes"),
    "s-ta1": ("1b42", 7000, 2, "Tempest, with its scenes"),
    "s-pk1": ("1606", 7000, 2, "Park, with its scenes"),
    "s-mt2": ("1542", 7000, 2, "Nebula, with its scenes"),
    "s-st1": ("142b", 7000, 2, "Storage, with its scenes"),
    "s-sh1": ("1416", 9000, 2, "Shaft and base, with their scenes"),
    "first-tb1": ("1a9d", 6000, 1, "Town 2, the first visit: five squads", 10),
    "crowd-tb1": ("1a9d", 6000, 3, "Town 2, the first visit, nobody is shot: a crowd", 10),
    "war-tb1": ("1a9d", 6400, 5, "Town 2, the first visit: the crowd is fired at, low over the houses", 10),
    "menu-tb1": ("1a9d", 6400, 4, "Town 2, the first visit: the pause menu in the crowd", 10),
    "camo-tc1": ("1739", 6000, 1, "Town 3, invisible enemies: what is behind them is bent", 26),
    "s-fb1": ("17f4", 7000, 2, "Factory 2, with its scenes: something invisible comes"),
    "s-tb1": ("1a9d", 8000, 2, "Town 2, the first visit, with its scene", 10),
}
FIRST, STEP = 2500, 500                                  # by then every place is loaded


def args_of(place):
    at, _, robot, _, *story = PLACES[place]
    return ["--stage", at, "--robot", str(robot)] + (["--story", str(story[0])] if story else [])


def lines(log):
    with open(log, errors="replace") as f:
        return f.read().splitlines()


def spans(L, end):
    """[(from, to, stage, what)] of the PLACE lines"""
    p = [l.split() for l in L if l.startswith("PLACE ")]
    p = [(int(x[1]), x[2], x[3]) for x in p if len(x) == 4]
    return [(a, (p[i + 1][0] if i + 1 < len(p) else end), s, w) for i, (a, s, w) in enumerate(p)]


def ppm(path):
    d = open(path, "rb").read()
    return d.split(b"\n", 3)[3] if d[:2] == b"P6" else d


def look(out, place):
    """what is wrong with a run, and what it saw"""
    log, bad = os.path.join(out, place, "log"), []
    if not os.path.exists(log):
        return ["no log"], ""
    L, n = lines(log), PLACES[place][1]
    if not any("end of run: exit code 0" in l for l in L):
        bad.append("did not reach its end")
    bad += [l.strip()[:120] for l in L if re.search(r"FATAL|DEADLOCK|not implemented", l)][:2]
    if halves := sum("a movie's halves at pass" in l for l in L):       # only the Vita's log has these
        bad.append("half of a movie missing in %d frames or more" % halves)
    S = [s for s in spans(L, n) if s[2] not in ("init", "title", "-")]
    want = place.split("-")[-1]
    want = {"ca": "ca1", "cb": "cb1", "tc": "tc1", "ta": "ta2", "tb": "tb1"}.get(want, want)
    if want not in [s[2] for s in S]:
        bad.append("never came to " + want)
    seen = {}
    for a, b, s, w in S:
        seen[s + " " + w] = seen.get(s + " " + w, 0) + b - a
    pics = sorted(f for f in os.listdir(os.path.join(out, place)) if f.endswith(".ppm"))
    black = [f for f in pics if max(ppm(os.path.join(out, place, f))[::97], default=0) < 24]
    if not pics:
        bad.append("no pictures")
    elif len(black) * 2 > len(pics):
        bad.append("%d of %d pictures black" % (len(black), len(pics)))
    return bad, ", ".join("%s %d" % x for x in seen.items())


def one(a, place):
    out = os.path.abspath(os.path.join(a.out, place))
    os.makedirs(os.path.join(out, "mc"), exist_ok=True)
    for f in os.listdir(out):
        if f.endswith(".ppm") or f == "log":
            os.remove(os.path.join(out, f))
    n = PLACES[place][1]
    cmd = [os.path.abspath(a.exe), "--elf", a.elf, "--disc", a.data, "--discmap", a.discmap, "--log", out + "/log", "--psp-layout", "--max-frames", str(n + 3),
           "--max-seconds", "240", "--memcard", out + "/mc", "--draw", "1", "--snd", "2", "--wide", "1", "--timing", str(STEP),
           "--shots", "%d-%d/%d:%s/" % (FIRST - 1, n - 1, STEP, out)] + args_of(place)
    if a.movies:
        cmd += ["--movies", a.movies]
    try:
        subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=260)
    except subprocess.TimeoutExpired:
        pass
    return place


def run(a):
    for k in ("elf", "data", "discmap", "movies"):
        if getattr(a, k):
            setattr(a, k, os.path.abspath(getattr(a, k)))
    todo = a.places or list(PLACES)
    wrong = 0
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        list(ex.map(lambda p: one(a, p), sorted(todo, key=lambda p: -PLACES[p][1])))
    for p in todo:
        bad, seen = look(a.out, p)
        wrong += bool(bad)
        print("%-10s %-4s %-34s %s" % (p, "BAD" if bad else "ok", PLACES[p][3], "; ".join(bad) if bad else seen))
    print("%d places, %d with something wrong" % (len(todo), wrong))
    return wrong != 0


def marks(out, place):
    st = {}
    for l in lines(os.path.join(out, place, "log")):
        m = re.match(r"STATE pass (\d+) .*data (\w+) heap (\w+)", l)
        if m:
            st[int(m[1])] = m[2] + m[3]
    pics = {f: hashlib.md5(ppm(os.path.join(out, place, f))).hexdigest() for f in os.listdir(os.path.join(out, place)) if f.endswith(".ppm")}
    return st, pics


def compare(a):
    both = [p for p in PLACES if all(os.path.exists(os.path.join(d, p, "log")) for d in (a.before, a.now))]
    differ = 0
    for p in both:
        (s0, p0), (s1, p1) = marks(a.before, p), marks(a.now, p)
        first = next((n for n in sorted(s0) if s0[n] != s1.get(n)), None)
        pics = [f for f in sorted(p0) if p0[f] != p1.get(f)]
        if first is not None or pics:
            differ += 1
            print("%-10s %s; %d of %d pictures differ" % (p, "memory differs from pass %d on" % first if first is not None else "memory same", len(pics), len(p0)))
    print("%d places compared, %d differ" % (len(both), differ))
    return differ != 0 or not both


def speed_of(log):
    """{(stage, what): [ms, passes, pictures, passes over 25 ms, longest]}

    A pass that left its picture out has next to no draws. So has a black screen, but that lasts: left out are at most GAP in a row."""
    GAP = 3
    L, R, few = lines(log), {}, []
    S = spans(L, 1 << 30)
    for l in L:
        if not l.startswith("EACH "):
            continue
        v = [int(x) for x in l.split()[1:]]
        if v[1] > 1000000:                               # stopped from outside
            continue
        s = next(((s, w) for a, b, s, w in S if a <= v[0] < b), None)
        if s is None or s[0] in ("init", "title", "-"):
            continue
        r = R.setdefault(s, [0, 0, 0, 0, 0])
        ms = v[1] / 1000
        r[0] += ms
        r[1] += 1
        r[2] += 1
        if v[7] <= 60:
            few.append(r)
        else:
            if len(few) <= GAP:
                for x in few:
                    x[2] -= 1
            few = []
        r[3] += ms > 25
        r[4] = max(r[4], ms)
    if len(few) <= GAP:
        for x in few:
            x[2] -= 1
    return R


def speed(a):
    all_ = [0, 0, 0, 0, 0]
    print("%-22s %-14s %9s %7s %9s %8s" % ("log", "place", "pictures", "speed", "over 25", "longest"))
    for log in a.logs:
        for (s, w), r in speed_of(log).items():
            if r[1] < 100:
                continue
            print("%-22s %-14s %7.1f/s %6.0f%% %8.1f%% %5.0f ms" % (os.path.basename(os.path.dirname(os.path.abspath(log)))[:22], s + " " + w, 1000 * r[2] / r[0],
                                                                    2000 * r[1] / r[0], 100 * r[3] / r[1], r[4]))
            all_ = [x + y for x, y in zip(all_[:4], r)] + [max(all_[4], r[4])]
    if all_[1]:
        r = all_
        print("%-22s %-14s %7.1f/s %6.0f%% %8.1f%% %5.0f ms" % ("all", "%d s" % (r[0] / 1000), 1000 * r[2] / r[0], 2000 * r[1] / r[0], 100 * r[3] / r[1], r[4]))
    return not all_[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("out")
    r.add_argument("places", nargs="*", metavar="PLACE")
    for k in ("elf", "data", "discmap"):
        r.add_argument("--" + k, required=True)
    r.add_argument("--exe", default="ps2rc_host")
    r.add_argument("--movies")
    r.add_argument("--jobs", type=int, default=8)
    c = sub.add_parser("compare")
    c.add_argument("before")
    c.add_argument("now")
    s = sub.add_parser("speed")
    s.add_argument("logs", nargs="+")
    g = sub.add_parser("args")
    g.add_argument("place", choices=PLACES)
    a = ap.parse_args()
    for p in getattr(a, "places", None) or []:
        if p not in PLACES:
            ap.error("no such place: %s (there are %s)" % (p, " ".join(PLACES)))
    if a.cmd == "args":
        x = args_of(a.place)
        print("\n".join(" ".join(x[i:i + 2]) for i in range(0, len(x), 2)))
        return 0
    return {"run": run, "compare": compare, "speed": speed}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
