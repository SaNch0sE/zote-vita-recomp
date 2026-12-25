"""status.json -> STATUS.md. Edit the json, then run this."""
import json
import os

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
s = json.load(open(os.path.join(HERE, "status.json"), encoding="utf-8"))
SIGN = {"done": "✅ done", "partial": "🔶 in progress", "todo": "⬜ to do"}
a = s["areas"]
n = {k: sum(x["state"] == k for x in a) for k in SIGN}
o = ["# Where it stands", "", "*Updated %s. Made from `status.json` by `scripts/status.py`.*" % s["updated"], "", s["summary"], "",
     "**%d of %d areas done, %d in progress, %d to do.** Areas are not equal in size, so this is no percentage of the work."
     % (n["done"], len(a), n["partial"], n["todo"]), ""]
for g in dict.fromkeys(x["group"] for x in a):
    o += ["## " + g, "", "| Area | State | Notes |", "| --- | --- | --- |"]
    o += ["| %s | %s | %s |" % (x["name"], SIGN[x["state"]], x["note"]) for x in a if x["group"] == g] + [""]
o += ["## Speed measured on the Vita", "", "444 MHz. One frame has 20 ms at 50 fps, 40 ms at 25 fps; each core has that much.", "",
      "| Date | Where | Core | Time per frame | Build |", "| --- | --- | --- | --- | --- |"]
o += ["| %s |" % " | ".join(r) for r in s["speed"]]
open(os.path.join(HERE, "STATUS.md"), "w", encoding="utf-8").write("\n".join(o) + "\n")
