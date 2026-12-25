"""The functions the faster translation variants must keep exact, because they do not follow the compiler's calling
convention (ps2rc.analysis.abi): pack.toml [translate] non_abi.

    python3 games/SLES-50111_v1.00/tools/non_abi.py <boot ELF> <out.json>"""
import collections
import json
import os
import sys

PACK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.dirname(PACK)))
from ps2rc import pack                                      # noqa: E402
from ps2rc.analysis.abi import Unit, analyse                # noqa: E402
from ps2rc.analysis.functions import discover_functions     # noqa: E402
from ps2rc.image import load_elf                            # noqa: E402


def main(elf, out):
    img = load_elf(elf).stripped()
    p = pack.load(os.path.basename(PACK))
    funcs = discover_functions(img, [tuple(p.get("memory.code"))],
                               extra_seeds=p.get("translate.extra_functions", [])).functions
    res = analyse([Unit("main", img, funcs)])
    exact = {a: v for (_u, a), v in sorted(res.items()) if v.exact}
    with open(out, "w", newline="\n") as f:
        json.dump({"exact_starts": {"main": ["%08x" % a for a in exact]},
                   "reasons": {"%08x" % a: sorted(v.reasons) for a, v in exact.items()}}, f, indent=1)
    print("%d of %d functions stay exact: %s" % (len(exact), len(res), dict(
        collections.Counter(r for v in exact.values() for r in v.reasons))))


if __name__ == "__main__":
    main(*sys.argv[1:])
