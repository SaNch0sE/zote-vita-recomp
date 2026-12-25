"""The functions whose memory accesses may reach hardware registers (pack.toml [build] trapset): every function that
builds an address in the EE register, VU memory or GS register ranges with LUI (directly or through an uncached /
kernel mirror), plus the ones in lists/trapset_extra.txt, which get such an address from data or a caller (the host
build reports them as ALIAS lines).

    python3 games/SLES-50111_v1.00/tools/trapset.py <boot ELF> <out>"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PACK = os.path.dirname(HERE)
sys.path.insert(0, os.path.dirname(os.path.dirname(PACK)))
from ps2rc import pack                                      # noqa: E402
from ps2rc.analysis.functions import discover_functions     # noqa: E402
from ps2rc.image import load_elf                            # noqa: E402

HARDWARE = {base + k for base in (0x1000, 0x1100, 0x1200, 0xB000, 0xB100, 0xB200) for k in (0, 1)}


def main(elf, out):
    img = load_elf(elf)
    p = pack.load(os.path.basename(PACK))
    seeds = p.get("translate.extra_functions", [])
    names = set()
    for a, f in discover_functions(img, [tuple(p.get("memory.code"))], extra_seeds=seeds).functions.items():
        words = (img.word(p) for p in f.addrs)
        if any(w >> 21 == 0x0F << 5 and w & 0xFFFF in HARDWARE for w in words):
            names.add("fn_%08x" % a)
    scanned = len(names)
    extra = os.path.join(PACK, "lists", "trapset_extra.txt")
    if os.path.exists(extra):
        with open(extra) as f:
            names |= {line.split("#")[0].strip() for line in f} - {""}
    with open(out, "w", newline="\n") as f:
        f.write("\n".join(sorted(names)) + "\n")
    print("trap set: %d functions (%d found by the scan)" % (len(names), scanned))


if __name__ == "__main__":
    main(*sys.argv[1:])
