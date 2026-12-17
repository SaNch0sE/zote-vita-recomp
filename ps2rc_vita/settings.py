"""The player's settings: the pack's template (cfgform format, = ps2rc.cfg as written) + the player's choices ->
(ps2rc.cfg text, extra args.txt lines). Keys of [settings] arg_keys are run options of the Vita runtime (msaa,
show_fps, audio): their lines in ps2rc.cfg become comments and their values go into args.txt."""
import os

from . import PACKS
from . import cfgform


def template(pack_name, vpack, lang="en"):
    names = vpack.get("settings", {}).get("template", {})
    name = names.get(lang) or names.get("en")
    if not name:
        return None
    with open(os.path.join(PACKS, name), encoding="utf-8") as f:
        return f.read()


def items(pack_name, vpack, lang="en"):
    """the form: English template for the control kinds, the language's for the descriptions"""
    base = cfgform.parse(template(pack_name, vpack, "en"))
    if lang != "en":
        loc = template(pack_name, vpack, lang)
        if loc:
            cfgform.merge_descriptions(base, cfgform.parse(loc))
    return base


def render(pack_name, vpack, values=None, lang="en"):
    """-> (cfg text, [args lines])"""
    st = vpack.get("settings", {})
    text = template(pack_name, vpack, lang)
    form = cfgform.parse(template(pack_name, vpack, "en"))
    vals = {s.key: s.default for s in cfgform.settings(form) if s.default is not None}
    for k, v in (values or {}).items():
        s = next((x for x in cfgform.settings(form) if x.key == k), None)
        vals[k] = s.normalize(v) if s else str(v)
    args = []
    arg_keys = st.get("arg_keys", {})
    for k, lines in arg_keys.items():
        if k in vals:
            args += [ln.replace("{v}", vals[k]) for ln in lines]
    text = cfgform.apply_to_text(text, {k: v for k, v in vals.items() if k not in arg_keys})
    out = []
    for ln in text.split("\n"):
        m = cfgform.SETTING.match(ln.strip())
        if m and m.group(1) in arg_keys:
            ln = "#%s=%s   (run option: written to args.txt by the converter)" % (m.group(1), vals[m.group(1)])
        out.append(ln)
    return "\n".join(out).rstrip("\n") + "\n", args
