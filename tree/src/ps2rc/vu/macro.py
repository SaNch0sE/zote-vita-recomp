"""VU0 macro mode (COP2) for the C back-end: C statements for the macro instructions and the EE<->VU0 transfers, and
the clean-lane analysis of back-end v3+ (operands known to be finite and not denormal skip the input clamp).

The C side lives in runtime/r5900_rt.h ("VU0 macro mode"): VU0 state in R5900Ctx.vu0, always_inline helpers
(vu0_fmac & co) that fold to straight-line code for the constant arguments emitted here. Semantics and the PCSX2
references: the "VU0 macro mode" section of r5900_rt.h.

Supported: FMAC add/sub/mul/madd/msub in every form (lane-wise, x/y/z/w broadcast, I, Q; Fd and ACC destinations),
VMOVE, VMR32, VABS, VNOP, VWAITQ, VRINIT/VRGET/VRNEXT/VRXOR, VCALLMS/VCALLMSR (rt_vu0_callms hook), LQC2, SQC2,
QMTC2, QMFC2, CFC2, CTC2 (+ .I/.NI), OPMULA/OPMSUB, MAX/MINI, FTOI/ITOF, DIV/SQRT/RSQRT, LQI/SQI on VU0 data memory
(rt_vu0_mem), CTC2 to CMSAR1 (rt_vu1_start hook). Everything else (CLIP, the integer and the other VU-memory
instructions, BC2x) is reported unsupported (stmt returns None).
"""
FIELDS = "xyzw"
_FAMILIES = ("vmadd", "vmsub", "vmul", "vadd", "vsub")          # longest prefixes first
_OP = {"vadd": "VU0_ADD", "vsub": "VU0_SUB", "vmul": "VU0_MUL", "vmadd": "VU0_MADD", "vmsub": "VU0_MSUB"}
_XFER = {"lqc2", "sqc2", "qmtc2", "qmfc2", "cfc2", "ctc2"}
ACC = 32                                                        # lane-state register index of ACC
# 2026-12 lever vcd (driver: translate.py --vcd SYM:ADDR,ADDR,...): a VCALLMS of a known entry calls the micro
#   program's entry function SYM_eNNN (ps2rc.vu.micro_gen --sym SYM --extern, the same translator and mode as the
#   HLE's copy) directly instead of rt_vu0_callms -> HLE hook -> dispatcher. rc_vu0d_ok (glue unit next to it): 0 until
#   the first call, which goes through rt_vu0_callms as before (the HLE's program-#0 check, milestone) and checks the
#   uploaded microcode itself; 1 = program #0, direct calls from then on; -1 = always the HLE path. Off: unchanged.
VCD = {"on": False, "sym": "vu0d", "entries": frozenset()}


def base_mnem(m):
    """Mnemonic without the dest suffix / interlock suffix: 'vmulax.xyz' -> 'vmulax', 'cfc2.i' -> 'cfc2'."""
    return m.split(".")[0]


def fmac(base):
    """(family, acc, kind) of an FMAC mnemonic base, else None. kind: '' lane-wise, 'x'..'w' broadcast, 'q', 'i'."""
    for fam in _FAMILIES:
        if base.startswith(fam):
            rest = base[len(fam):]
            acc = rest.startswith("a")
            kind = rest[1:] if acc else rest
            return (fam, acc, kind) if kind in ("", "x", "y", "z", "w", "q", "i") else None
    return None


def handles(insn):
    """True for the instructions this module translates (or rejects): COP2 macro mode and the VU0 transfers."""
    m = insn.mnem
    return m.startswith("v") or base_mnem(m) in _XFER


# FMAC instructions of functions that read the MAC or the status register (CFC2 of VI17 / VI16): these also set the flags.
# Set by the back-end for each function. The flags of an FMAC in another function than the reader are not seen.
FLAG_PCS = frozenset()


def flag_pcs(insns):
    """The FMACs among one function's instructions that must set the flags."""
    if not any(base_mnem(i.mnem) == "cfc2" and i.ops[1][1] in (16, 17) for i in insns):
        return frozenset()
    return frozenset(i.pc for i in insns if i.mnem.startswith("v") and fmac(base_mnem(i.mnem)))


def _flagged(calc, assign, lanes):
    """Statement: the lanes x<i>_ computed, assigned, and the flags set from them."""
    return "{ uint32_t %s; %s vu0_flags(c, 0x%x, %s); }" % (
        ", ".join(calc), " ".join(assign), sum(8 >> i for i in lanes),
        ", ".join("x%d_" % i if i in lanes else "0u" for i in range(4)))


def _lanes(comps):
    return [FIELDS.index(ch) for ch in comps]


def _dest(comps):
    """C dest field mask: x = 8, y = 4, z = 2, w = 1 (the instruction's bits 24..21)."""
    return sum(8 >> i for i in _lanes(comps))


def _clean(st, n, i):
    return n == 0 or bool(st >> (4 * n + i) & 1)


def stmt(insn, st, R, W, mem_addr):
    """C statement(s) for one VU0 instruction, or None when unsupported. st: clean-lane state before the instruction
    (int bit 4*n+i = lane i of VF[n], ACC = n 32) or None (no knowledge: clamp every operand, clamp results).
    R/W/mem_addr: the back-end's GPR read / GPR write / effective-address helpers."""
    m, o = insn.mnem, insn.ops
    base = base_mnem(m)
    # ---- transfers
    if base == "lqc2":
        t = o[0][1]
        return "rt_lq(c, %s, &c->vu0.vf[%d]);" % (mem_addr(o[1]), t) if t else ";"
    if base == "sqc2":
        t = o[0][1]
        if t == 0:
            return "{ const R5900Reg128 t_ = vu0_vf(c, 0); rt_sq(c, %s, &t_); }" % mem_addr(o[1])
        return "rt_sq(c, %s, &c->vu0.vf[%d]);" % (mem_addr(o[1]), t)
    if base == "qmtc2":
        rt, d = o[0][1], o[1][1]
        if d == 0:
            return ";"
        if rt == 0:
            return "c->vu0.vf[%d].d[0] = 0; c->vu0.vf[%d].d[1] = 0;" % (d, d)
        return "c->vu0.vf[%d] = c->r[%d];" % (d, rt)
    if base == "qmfc2":
        rt, d = o[0][1], o[1][1]
        return "c->r[%d] = vu0_vf(c, %d);" % (rt, d) if rt else ";"
    if base == "cfc2":
        return W(o[0][1], "vu0_cfc2(c, %d)" % o[1][1]) or ";"
    if base == "ctc2":
        if o[1][1] == 31:                          # CMSAR1: starts a VU1 micro program (HLE hook, fatal without one)
            return "rt_vu1_start(c, 0x%08xu, (uint32_t)%s);" % (insn.pc, R(o[0][1]))
        return "vu0_ctc2(c, %d, (uint32_t)%s);" % (o[1][1], R(o[0][1]))
    # ---- macro instructions
    f = fmac(base)
    if f is not None:
        fam, acc, kind = f
        comps = o[0][1] if o[0][0] == "acc" else o[0][2]
        d = ACC if o[0][0] == "acc" else o[0][1]
        flags = insn.pc in FLAG_PCS
        if d == 0 and not flags:
            return ";"                             # VF00 is read-only
        s = o[1][1]
        if kind == "q":
            t, bc = "VU0_QREG", 0
        elif kind == "i":
            t, bc = "VU0_IREG", 0
        else:
            t, bc = o[2][1], (FIELDS.index(kind) if kind else -1)
        cl, fast = 0, 0
        if st is not None:
            lanes = _lanes(comps)
            fast = 1
            if all(_clean(st, s, i) for i in lanes):
                cl |= 1
            if kind in ("q", "i"):
                pass
            elif kind and _clean(st, t, bc):
                cl |= 2
            elif not kind and all(_clean(st, t, i) for i in lanes):
                cl |= 2
            if fam in ("vmadd", "vmsub") and all(_clean(st, ACC, i) for i in lanes):
                cl |= 4
        if flags:
            lanes, file = _lanes(comps), "c->vu0.acc" if d == ACC else "c->vu0.vf[%d]" % d
            return _flagged(["x%d_ = vu0_fmac1(%s, c->vu0.acc.w[%d], vu0_lane(c, %d, %d), vu0_lane(c, %s, %d), %d, %d)" % (
                i, _OP[fam], i, s, i, t, i if bc < 0 else bc, cl, fast) for i in lanes],
                            ["%s.w[%d] = x%d_;" % (file, i, i) for i in lanes if d], lanes)
        return "vu0_fmac(c, %s, %s, 0x%x, %d, %s, %d, %d, %d);" % (
            _OP[fam], "VU0_ACC" if d == ACC else d, _dest(comps), s, t, bc, cl, fast)
    if base in ("vmove", "vmr32", "vabs"):
        t, s = o[0][1], o[1][1]
        if t == 0:
            return ";"
        return "vu0_move(c, 0x%x, %d, %d, %d, %d);" % (_dest(o[0][2]), t, s, base == "vmr32", base == "vabs")
    if base in ("vnop", "vwaitq"):
        return ";"
    if base in ("vrinit", "vrxor"):
        s, fsf = o[1][1], FIELDS.index(o[1][2])
        return "vu0_%s(c, vu0_lane(c, %d, %d));" % (base[1:], s, fsf)
    if base == "vrget":
        t = o[0][1]
        return "vu0_fill(c, 0x%x, %d, c->vu0.vi[20]);" % (_dest(o[0][2]), t) if t else ";"
    if base == "vrnext":                           # the LFSR advances even when the result goes to VF00 (microVU)
        t = o[0][1]
        if t == 0:
            return "(void)vu0_rnext(c);"
        return "{ uint32_t r_ = vu0_rnext(c); vu0_fill(c, 0x%x, %d, r_); }" % (_dest(o[0][2]), t)
    # flush kind "vcm": the back-end's full ("fatal") flush, or with the lever vcm only the VU0 lanes
    if base == "vcallms":
        if VCD["on"] and o[0][1] in VCD["entries"]:      # lever vcd: the entry function directly
            return ("{ /*FLUSH@i%08x|vcm*/ if (__builtin_expect(rc_vu0d_ok > 0, 1)) %s_e%03x(c); "
                    "else rc_vu0d_call(c, 0x%08xu, 0x%xu); }"
                    % (insn.pc, VCD["sym"], o[0][1] // 8, insn.pc, o[0][1]))
        return "{ /*FLUSH@i%08x|vcm*/ rt_vu0_callms(c, 0x%08xu, 0x%xu); }" % (insn.pc, insn.pc, o[0][1])
    if base == "vcallmsr":
        return ("{ /*FLUSH@i%08x|vcm*/ rt_vu0_callms(c, 0x%08xu, (c->vu0.vi[27] & 0xFFFFu) * 8u); }"
                % (insn.pc, insn.pc))
    return _ext(insn, lambda n, i: "c->vu0.acc.w[%d]" % i if n == ACC else "vu0_lane(c, %d, %d)" % (n, i),
                lambda n, i, v: "c->vu0.%s.w[%d] = %s;" % ("acc" if n == ACC else "vf[%d]" % n, i, v))


_CONV = {"vftoi0": 0, "vftoi4": 4, "vftoi12": 12, "vftoi15": 15, "vitof0": 0, "vitof4": 4, "vitof12": 12, "vitof15": 15}
_FDIV = {"vdiv", "vsqrt", "vrsqrt"}
_OPM = {"vopmula", "vopmsub"}


def minmax(base):
    """(helper, kind) of a MAX / MINI mnemonic base, else None. kind: '' lane-wise, 'x'..'w' broadcast, 'i'."""
    for p, fn in (("vmax", "fpu_max"), ("vmini", "fpu_min")):
        if base.startswith(p) and base[len(p):] in ("", "x", "y", "z", "w", "i"):
            return fn, base[len(p):]
    return None


def _ext(insn, rd, wr):
    """The instructions of _CONV, _FDIV, _OPM, MAX / MINI and LQI / SQI, or None. rd(n, i): C expression of lane i of
    VF[n] (ACC = 32); wr(n, i, value): the C assignment to it. All results are computed before the first write."""
    m, o = insn.mnem, insn.ops
    base = base_mnem(m)

    def lanes(d, exprs):
        if d == 0:
            return ";"                             # VF00 is read-only
        return "{ uint32_t %s; %s }" % (", ".join("x%d_ = %s" % (i, e) for i, e in exprs),
                                       " ".join(wr(d, i, "x%d_" % i) for i, _e in exprs))
    if base in _CONV:
        fn = "vu0_ftoi" if base.startswith("vf") else "vu0_itof"
        return lanes(o[0][1], [(i, "%s(%s, %d)" % (fn, rd(o[1][1], i), _CONV[base])) for i in _lanes(o[0][2])])
    if base in _OPM:                               # outer product: x = s.y * t.z, y = s.z * t.x, z = s.x * t.y
        d = ACC if o[0][0] == "acc" else o[0][1]
        s, t = o[1][1], o[2][1]
        op = "VU0_MUL" if base == "vopmula" else "VU0_MSUB"
        return lanes(d, [(i, "vu0_fmac1(%s, %s, %s, %s, 0, 0)" % (
            op, "0u" if op == "VU0_MUL" else rd(ACC, i), rd(s, (i + 1) % 3), rd(t, (i + 2) % 3))) for i in range(3)])
    mm = minmax(base)
    if mm is not None:
        fn, kind = mm
        return lanes(o[0][1], [(i, "%s(%s, %s)" % (fn, rd(o[1][1], i), "c->vu0.vi[21]" if kind == "i" else
                                                  rd(o[2][1], FIELDS.index(kind) if kind else i)))
                               for i in _lanes(o[0][2])])
    if base in _FDIV:
        return "c->vu0.vi[22] = vu0_%s(%s);" % (base[1:], ", ".join(rd(x[1], FIELDS.index(x[2])) for x in o[1:]))
    if base == "vlqi":
        t, a = o[0][1], o[1][1]
        body = " ".join(wr(t, i, "q_->w[%d]" % i) for i in _lanes(o[0][2])) if t else ""
        return "{ const R5900Reg128 *q_ = vu0_mem(c, 0x%08xu, %d); %s vu0_viinc(c, %d); }" % (insn.pc, a, body, a)
    if base == "vsqi":
        s, a = o[0][1], o[1][1]
        return "{ R5900Reg128 *q_ = vu0_mem(c, 0x%08xu, %d); %s vu0_viinc(c, %d); }" % (
            insn.pc, a, " ".join("q_->w[%d] = %s;" % (i, rd(s, i)) for i in _lanes(o[0][2])), a)
    return None


def _ext_dest(insn):
    """VF register (32 = ACC) an instruction of _ext writes, 0 when none."""
    o, base = insn.ops, base_mnem(insn.mnem)
    if base in _CONV or base in _OPM or base == "vlqi" or minmax(base) is not None:
        return ACC if o[0][0] == "acc" else o[0][1]
    return 0


# ---------------------------------------------------------------- lever vfloc
# VF01-VF31 and ACC lanes in C locals v<n>_<lane> / va_<lane> (uint32_t raw bits) inside an ABI-mode function; the
# back-end writes the lanes the function writes back to c->vu0 at every boundary (calls, returns, syscalls, fatal
# points, VCALLMS) and reloads them after calls and VCALLMS - the context holds the guest VU0 state wherever anything
# else can observe it. VF00, I, Q, R and the VI registers stay in the context.
def _lv(n, i):
    """Local (or constant) for lane i of VF[n]."""
    if n == 0:
        return "0x3F800000u" if i == 3 else "0u"
    return "v%d_%d" % (n, i)


def vf_writes(insn):
    """VF registers (32 = ACC) an instruction writes; -1 for VCALLMS (the micro subroutine may write any)."""
    m, o = insn.mnem, insn.ops
    base = base_mnem(m)
    if base in ("vcallms", "vcallmsr"):
        return -1
    if base == "lqc2":
        return {o[0][1]} - {0}
    if base == "qmtc2":
        return {o[1][1]} - {0}
    f = fmac(base) if m.startswith("v") else None
    if f is not None:
        return {ACC if o[0][0] == "acc" else o[0][1]} - {0}
    if base in ("vmove", "vmr32", "vabs", "vrget", "vrnext"):
        return {o[0][1]} - {0}
    return {_ext_dest(insn)} - {0}


def stmt_loc(insn, st, R, W, mem_addr):
    """stmt() with the VF / ACC lanes in C locals (lever vfloc)."""
    m, o = insn.mnem, insn.ops
    base = base_mnem(m)
    if base == "lqc2":
        t = o[0][1]
        if not t:
            return ";"
        return "{ R5900Reg128 q_; rt_lq(c, %s, &q_); %s }" % (
            mem_addr(o[1]), " ".join("v%d_%d = q_.w[%d];" % (t, i, i) for i in range(4)))
    if base == "sqc2":
        t = o[0][1]
        return "{ R5900Reg128 q_; %s rt_sq(c, %s, &q_); }" % (
            " ".join("q_.w[%d] = %s;" % (i, _lv(t, i)) for i in range(4)), mem_addr(o[1]))
    if base == "qmtc2":
        rt, d = o[0][1], o[1][1]
        if d == 0:
            return ";"
        return " ".join("v%d_%d = %s;" % (d, i, "0u" if rt == 0 else "c->r[%d].w[%d]" % (rt, i)) for i in range(4))
    if base == "qmfc2":
        rt, d = o[0][1], o[1][1]
        return " ".join("c->r[%d].w[%d] = %s;" % (rt, i, _lv(d, i)) for i in range(4)) if rt else ";"
    if base in ("cfc2", "ctc2", "vnop", "vwaitq", "vcallms", "vcallmsr"):
        s = stmt(insn, st, R, W, mem_addr)
        if s is not None and base in ("vcallms", "vcallmsr"):
            s = s[:-1] + "/*VRELOAD*/ }"                 # the micro subroutine works on c->vu0
        return s
    f = fmac(base)
    if f is not None:
        fam, acc, kind = f
        comps = o[0][1] if o[0][0] == "acc" else o[0][2]
        d = ACC if o[0][0] == "acc" else o[0][1]
        flags = insn.pc in FLAG_PCS
        if d == 0 and not flags:
            return ";"
        s = o[1][1]
        if kind == "q":
            t, bc = "Q", 0
        elif kind == "i":
            t, bc = "I", 0
        else:
            t, bc = o[2][1], (FIELDS.index(kind) if kind else -1)
        cl, fast = 0, 0
        if st is not None:
            lanes = _lanes(comps)
            fast = 1
            if all(_clean(st, s, i) for i in lanes):
                cl |= 1
            if kind in ("q", "i"):
                pass
            elif kind and _clean(st, t, bc):
                cl |= 2
            elif not kind and all(_clean(st, t, i) for i in lanes):
                cl |= 2
            if fam in ("vmadd", "vmsub") and all(_clean(st, ACC, i) for i in lanes):
                cl |= 4
        calc, assign = [], []
        for i in _lanes(comps):
            tv = ("c->vu0.vi[21]" if t == "I" else "c->vu0.vi[22]" if t == "Q" else
                  _lv(t, i if bc < 0 else bc))
            calc.append("x%d_ = vu0_fmac1(%s, va_%d, %s, %s, %d, %d)" % (i, _OP[fam], i, _lv(s, i), tv, cl, fast)
                        if fam in ("vmadd", "vmsub") else
                        "x%d_ = vu0_fmac1(%s, 0u, %s, %s, %d, %d)" % (i, _OP[fam], _lv(s, i), tv, cl, fast))
            if d:
                assign.append("%s = x%d_;" % ("va_%d" % i if d == ACC else "v%d_%d" % (d, i), i))
        if flags:
            return _flagged(calc, assign, _lanes(comps))
        return "{ uint32_t %s; %s }" % (", ".join(calc), " ".join(assign))
    if base in ("vmove", "vmr32", "vabs"):
        t, s = o[0][1], o[1][1]
        if t == 0:
            return ";"
        rot = 1 if base == "vmr32" else 0
        mask = " & 0x7FFFFFFFu" if base == "vabs" else ""
        lanes = _lanes(o[0][2])
        return "{ uint32_t %s; %s }" % (", ".join("x%d_ = %s%s" % (i, _lv(s, (i + rot) & 3), mask) for i in lanes),
                                       " ".join("v%d_%d = x%d_;" % (t, i, i) for i in lanes))
    if base in ("vrinit", "vrxor"):
        s, fsf = o[1][1], FIELDS.index(o[1][2])
        return "vu0_%s(c, %s);" % (base[1:], _lv(s, fsf))
    if base == "vrget":
        t = o[0][1]
        return " ".join("v%d_%d = c->vu0.vi[20];" % (t, i) for i in _lanes(o[0][2])) if t else ";"
    if base == "vrnext":
        t = o[0][1]
        if t == 0:
            return "(void)vu0_rnext(c);"
        return "{ uint32_t r_ = vu0_rnext(c); %s }" % " ".join("v%d_%d = r_;" % (t, i) for i in _lanes(o[0][2]))
    return _ext(insn, lambda n, i: "va_%d" % i if n == ACC else _lv(n, i),
                lambda n, i, v: "%s = %s;" % ("va_%d" % i if n == ACC else "v%d_%d" % (n, i), v))


def fmac_lanes(insn, st):
    """Lever lazy (back-end): (reads, writes, clean) of an FMAC instruction in the vfloc form, else None. reads /
    writes: the lane locals (stmt_loc names; VF00 lanes left out) the instruction reads / writes; clean: every operand
    the instruction clamps is known clean under `st` (then the fast lazy form equals the normal one). Q / I operands
    (context registers) are never clean."""
    m, o = insn.mnem, insn.ops
    f = fmac(base_mnem(m)) if m.startswith("v") else None
    if f is None or st is None:
        return None
    fam, _acc, kind = f
    comps = o[0][1] if o[0][0] == "acc" else o[0][2]
    d = ACC if o[0][0] == "acc" else o[0][1]
    if d == 0:
        return None
    s = o[1][1]
    lanes = _lanes(comps)
    madd = fam in ("vmadd", "vmsub")
    reads, clean = set(), all(_clean(st, s, i) for i in lanes)
    for i in lanes:
        if s:
            reads.add("v%d_%d" % (s, i))
        if kind not in ("q", "i"):
            t, j = o[2][1], (FIELDS.index(kind) if kind else i)
            if t:
                reads.add("v%d_%d" % (t, j))
            clean = clean and _clean(st, t, j)
        if madd:
            reads.add("va_%d" % i)
            clean = clean and _clean(st, ACC, i)
    if kind in ("q", "i"):
        clean = False
    writes = {("va_%d" % i) if d == ACC else ("v%d_%d" % (d, i)) for i in lanes}
    return reads, writes, clean


def move_lanes(insn):
    """Lever lazy: [(dest lane local, source lane local or None for VF00)] of VMOVE / VMR32 / VABS (vfloc form)."""
    m, o = insn.mnem, insn.ops
    base = base_mnem(m)
    if base not in ("vmove", "vmr32", "vabs") or o[0][1] == 0:
        return None
    t, s = o[0][1], o[1][1]
    rot = 1 if base == "vmr32" else 0
    return [("v%d_%d" % (t, i), ("v%d_%d" % (s, (i + rot) & 3)) if s else None) for i in _lanes(o[0][2])]


# ---------------------------------------------------------------- clean-lane analysis (back-end v3+)
def transfer(insn, st):
    """Clean-lane state after `insn`. Clean = finite and not denormal (the input clamp is the identity): FMAC results
    (round-toward-zero cannot overflow to Inf, flush-to-zero removes denormals), R-register values (1.0 + mantissa),
    moves of clean lanes. LQC2/QMTC2 load unknown bits; a micro subroutine may write anything."""
    m, o = insn.mnem, insn.ops
    base = base_mnem(m)
    if base == "lqc2" and o[0][1]:
        return st & ~(0xF << 4 * o[0][1])
    if base == "qmtc2" and o[1][1]:
        return st & ~(0xF << 4 * o[1][1])
    if base in ("vcallms", "vcallmsr"):
        return 0
    if not m.startswith("v"):
        return st
    if fmac(base) is not None:
        n = ACC if o[0][0] == "acc" else o[0][1]
        comps = o[0][1] if o[0][0] == "acc" else o[0][2]
        if n == 0:
            return st
        return st | sum(1 << (4 * n + i) for i in _lanes(comps))
    if base in ("vmove", "vmr32", "vabs"):
        t, s = o[0][1], o[1][1]
        if t == 0:
            return st
        rot = 1 if base == "vmr32" else 0
        new = st
        for i in _lanes(o[0][2]):
            bit = 1 << (4 * t + i)
            new = new | bit if _clean(st, s, (i + rot) & 3) else new & ~bit
        return new
    if base in ("vrget", "vrnext") and o[0][1]:
        return st | sum(1 << (4 * o[0][1] + i) for i in _lanes(o[0][2]))
    n = _ext_dest(insn)
    if n:
        bits = sum(1 << (4 * n + i) for i in (range(3) if base in _OPM else _lanes(o[0][2])))
        return st | bits if base in _OPM or base.startswith("vitof") else st & ~bits
    return st


def clean_states(img, start, addrs, jump_tables, func_starts):
    """{address: clean-lane state before the instruction} (None: unreachable) for one function, or None when the
    function has no VU0 instruction. Function entry and every call return start with nothing known."""
    import heapq

    from ..backend_c import fn_cfg
    if not any(img.word(a) >> 26 in (0x12, 0x36, 0x3E) for a in addrs):     # no COP2 / LQC2 / SQC2 word
        return None
    f = fn_cfg(img, start, addrs, jump_tables, func_starts)
    din = {a: None for a in f.addrs}
    if start not in din:
        return din
    din[start] = 0
    work, pending = [start], {start}
    while work:
        a = heapq.heappop(work)
        pending.discard(a)
        out = transfer(f.insn[a], din[a])
        for t, e in f.succ[a]:
            v = 0 if e is not None else out
            cur = din[t]
            new = v if cur is None else cur & v
            if new != cur:
                din[t] = new
                if t not in pending:
                    pending.add(t)
                    heapq.heappush(work, t)
    return din
