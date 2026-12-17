"""Start the PS2RC-Vita converter from its folder (works under an isolated Python: -I -S -B).
    python convert.py <disc.iso> --out DIR [options]   (python convert.py --help)"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ps2rc_vita.__main__ import main  # noqa: E402

sys.exit(main())
