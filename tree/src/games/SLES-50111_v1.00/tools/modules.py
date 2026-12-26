"""Makes the pack's generated C modules for a developer build: python tools/modules.py DISC_DIR OUT_DIR

The converter does the same with [[convert.generators]] on the player's computer. The output is translated game code:
it stays in the work folder and is never distributed."""
import importlib
import os
import subprocess
import sys

PACK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.dirname(PACK)))
from ps2rc import pack  # noqa: E402

disc, out = sys.argv[1:3]
os.makedirs(out, exist_ok=True)
for g in pack.load(os.path.basename(PACK)).get("convert.generators"):
    if g["kind"] == "iop":
        subprocess.run([sys.executable, "-m", "ps2rc.iop", "gen", os.path.join(disc, g["input"]), "-o", os.path.join(out, g["out"]),
                        "--sym", g["sym"]], check=True, env=dict(os.environ, PYTHONPATH=sys.path[0]))
        continue
    module, fn = g["module"].split(":")
    getattr(importlib.import_module(module), fn)(os.path.join(disc, g["input"]), os.path.join(out, g["out"]), **g["args"])
