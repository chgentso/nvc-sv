#
#  Copyright (C) 2026  Christos Gentsos
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation, either version 3 of the License, or
#  (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
#

"""Typed IR of a SystemVerilog case (tier S1).

Same machinery as ir.py (dataclass nodes with a JSON tag `k`, lossless
to_json/from_json through ir.to_json / ir.from_json); the node kinds start
with "sv_" so they never clash with the VHDL nodes.  SV has its own node set
because its expression rules differ from VHDL's: widths and signedness are
context determined (LRM 11.6, 11.8), so an expression carries its
self-determined type in `t` and an assignment may extend or truncate it;
the printer writes the expression as it is and the LRM fixes the result.
There is no value model: the cases are compared between simulators.

Legality by construction, re-checked by check():
- one driver per variable (a generate-for may drive the bits of a net);
- combinational drivers read only names of a lower rank, registers, inputs
  (no combinational loops); `always @*` reads only "quiet" names (no event
  at time 0, LRM 9.4.2.2: it does not run at time 0 by itself);
- flip-flops of the derived clock domain do not read names that change at
  the clk2 rising edge (they run in a later NBA iteration of the same time
  step, where those names already have their new value: an order the LRM
  leaves open, LRM 4.4);
- indexes may be out of range only where the profile allows it (x reads,
  ignored writes, LRM 11.5.1 / 7.4.6).
The change-time classes and the quiet flag are generator facts recorded on
every signal (`times`, `quiet`, `rank`) so check() can verify them.
"""

from dataclasses import field
from typing import Any, List, Optional

from . import ir
from .ir import node, IRError

# ------------------------------------------------------------------ types


@node("sv_vec")
class SvT:
    """Packed vector: logic (4-state) or bit (2-state); scalar=True prints
    without a range (w must be 1)."""
    w: int
    signed: bool = False
    bit: bool = False
    scalar: bool = False


@node("sv_field")
class SvField:
    name: str
    t: Any                  # SvT


@node("sv_struct")
class SvStruct:
    """Packed struct (first field is the most significant)."""
    name: str
    fields: List[SvField]


@node("sv_mem")
class SvMem:
    """Unpacked array elem [0:depth-1]."""
    elem: Any               # SvT
    depth: int
    init: Optional[str] = None   # bit string of the '{default: ...} value


# ------------------------------------------------------------ expressions


@node("sv_ref")
class SRef:
    t: Any
    name: str


@node("sv_const")
class SConst:
    """Sized literal, value MSB first over 01xz."""
    t: Any
    value: str


@node("sv_idx")
class SIdx:
    """Constant index or start of a select, printed as a decimal int
    (t is the 32-bit int type)."""
    t: Any
    value: int


@node("sv_gvar")
class SGVar:
    """Generate variable in an index: mul*var + add (32-bit int)."""
    t: Any
    var: str
    mul: int = 1
    add: int = 0


@node("sv_bsel")
class SBsel:
    t: Any
    base: Any               # SRef
    idx: Any                # SConst / SGVar / dynamic expression


@node("sv_psel")
class SPsel:
    t: Any
    base: Any
    hi: int
    lo: int


@node("sv_ipsel")
class SIpsel:
    """base[start +: width] (down=False) or base[start -: width]."""
    t: Any
    base: Any
    start: Any
    width: int
    down: bool = False


@node("sv_fsel")
class SFsel:
    t: Any
    base: Any               # SRef of a struct
    field: str


@node("sv_msel")
class SMsel:
    t: Any
    mem: str
    idx: Any


@node("sv_cat")
class SCat:
    t: Any
    parts: List[Any]


@node("sv_rep")
class SRep:
    t: Any
    n: int
    a: Any


@node("sv_un")
class SUn:
    t: Any
    op: str                 # ~ - ! & | ^ ~& ~| ~^
    a: Any


@node("sv_bin")
class SBin:
    t: Any
    op: str
    a: Any
    b: Any


@node("sv_cond")
class SCond:
    t: Any
    c: Any
    a: Any
    b: Any


@node("sv_cast")
class SCast:
    """kind: signed, unsigned or size (W'(a), W = t.w)."""
    t: Any
    kind: str
    a: Any


@node("sv_svafn")
class SSvaFn:
    """Sampled-value / SVA function: $rose, $fell, $stable, $changed,
    $isunknown, or $past (optional ticks > 0)."""
    t: Any
    fn: str
    a: Any
    ticks: int = 0


# ------------------------------------------------------------- statements


@node("sv_asg")
class SAsg:
    target: Any             # SRef SBsel SPsel SIpsel SFsel SMsel
    value: Any
    nba: bool = False


@node("sv_display")
class SDisplay:
    """Display or severity task: kind in ("display", "error", "warning").
    display emits `FZ R %0d %m <tag> ...`; error/warning emit `%m <tag> ...`."""
    kind: str
    tag: str
    args: List[Any] = field(default_factory=list)


@node("sv_imm_assert")
class SImmAssert:
    """Simple immediate assertion: assert (cond) [pass_body] [else fail_body]."""
    cond: Any
    pass_body: Optional[List[Any]] = None
    fail_body: Optional[List[Any]] = None


@node("sv_if")
class SIf:
    cond: Any
    then: List[Any]
    els: Optional[List[Any]] = None


@node("sv_item")
class SItem:
    labels: List[str]       # literal bit strings (01xz?), width of sel
    body: List[Any]


@node("sv_case")
class SCase:
    kind: str               # case casez
    qual: str               # "" unique unique0 priority
    sel: Any
    items: List[SItem]
    default: Optional[List[Any]] = None


@node("sv_local")
class SLocal:
    name: str
    t: Any


# ----------------------------------------------------------- module items


@node("sv_signal")
class SSignal:
    """Variable or net.  rank/quiet/times are generator facts (see the
    module docstring); kind: in reg comb star mem inst clk gen."""
    name: str
    t: Any
    net: bool = False
    init: Optional[str] = None
    kind: str = "comb"
    rank: int = 0
    quiet: bool = False
    times: List[str] = field(default_factory=list)


@node("sv_port")
class SPort:
    name: str
    dir: str                # in out
    t: Any


@node("sv_assign")
class SAssign:
    label: str
    target: Any
    value: Any


@node("sv_comb")
class SComb:
    """always_comb (star=False) or always @* (star=True)."""
    label: str
    star: bool
    locals: List[SLocal]
    body: List[Any]


@node("sv_reset")
class SReset:
    signal: str
    level: str              # active level "1" / "0"
    asyn: bool
    body: List[Any]


@node("sv_ff")
class SFF:
    """always_ff (plain=False) or always; edge pos/neg."""
    label: str
    clock: str
    edge: str
    reset: Optional[SReset]
    locals: List[SLocal]
    body: List[Any]
    plain: bool = False
    clock_bit: Optional[int] = None


@node("sv_init")
class SInit:
    """Constant initial block (module-level variable initialisation)."""
    label: str
    body: List[Any]


@node("sv_pmap")
class SPMap:
    formal: str
    actual: str     # a net, or a concatenation of nets "{a,b}" (MSB first)


def pm_names(pm):
    """The nets of the actual of a port map, MSB first"""
    a = pm.actual
    if a.startswith("{"):
        return [x.strip() for x in a[1:-1].split(",")]
    return [a]


@node("sv_inst")
class SInst:
    label: str
    module: str
    ports: List[SPMap]
    # overrides of module parameters (#(.P(v))); a parameter not listed keeps
    # its default
    params: List[Any] = field(default_factory=list)   # SLParam


@node("sv_genfor")
class SGenFor:
    label: str
    var: str
    n: int
    items: List[Any]        # SAssign whose target is a bit select by var


@node("sv_lparam")
class SLParam:
    name: str
    value: int


@node("sv_genif")
class SGenIf:
    label: str
    param: str
    op: str                 # < > == !=
    value: int
    then: List[Any]
    els: List[Any]


@node("sv_monitor")
class SMonitor:
    label: str
    signal: str


@node("sv_assert_prop")
class SAssertProp:
    """Module-level concurrent assertion directive:
    label: kind property (@(edge clock) [disable iff (disable)] prop)
      [pass_body] [else fail_body];
    op: "" (boolean invariant), "|->", "|=>", "##1|->", "|->##1"."""
    label: str
    clock: str
    edge: str
    disable: Optional[Any]
    op: str
    ante: Optional[Any]
    conseq: Any
    mid: Optional[Any] = None
    pass_body: Optional[List[Any]] = None
    fail_body: Optional[List[Any]] = None
    kind: str = "assert"


@node("sv_module")
class SModule:
    name: str
    ports: List[SPort]
    typedefs: List[SvStruct]
    lparams: List[SLParam]
    signals: List[SSignal]
    items: List[Any]
    # overridable parameters, `module m #(parameter int P = v)`: readable
    # constants inside the module, set per instance (whole-design
    # optimisation tests: constants through the hierarchy)
    params: List[SLParam] = field(default_factory=list)
    # tier S1N cells: the text of the module (or of several), printed as it
    # is; ports, signals and params declare its interface to check() and it
    # has no items
    raw: str = ""


@node("sv_design")
class SDesign:
    top: str
    modules: List[SModule]  # children before parents


# -------------------------------------------------------------- testbench


@node("sv_clock")
class SClock:
    """Clock port of the DUT: 0 at time 0, first toggle at phase_ns, then
    every half_ns."""
    port: str
    half_ns: int
    phase_ns: int


@node("sv_tbreset")
class STbReset:
    port: str
    level: str              # active level
    assert_ns: int
    release_ns: int
    xz_ns: int = 0
    xz_val: str = ""
    xz_end_ns: int = 0
    xz_end_val: str = ""
    xz_rel_ns: int = 0


@node("sv_input")
class SInput:
    """Values per cycle (01xz strings).  Value 0 is applied at time
    FIRST_NS with a blocking assignment; value c > 0: mode fall = NBA at
    the falling edge of clk of cycle c, rise = NBA at the rising edge,
    offset = blocking at the rising edge + offset_ns."""
    port: str
    mode: str
    offset_ns: int
    values: List[str]


@node("sv_tb")
class STb:
    period_ns: int
    cycles: int
    clocks: List[SClock]
    reset: Optional[STbReset]
    inputs: List[SInput]
    observe: Any            # ir.Observe
    dump: List[str]         # hierarchical names (below dut) in the final dump
    clean_from: int = 0     # first sampler cycle of the 2-state projection
    # access specs ("r:GLOB", "rw:GLOB", "-GLOB") of the access file of the
    # case (--access-file); empty: the case has no access file
    access: List[str] = field(default_factory=list)
    # lines printed in the testbench module after the design instance
    # (tier S1N: the instance of the global reset module)
    extra: List[str] = field(default_factory=list)


@node("sv_case_")
class SvCase:
    schema: int
    seed: int
    tier: str
    profile: str
    features: List[str]
    clean: bool             # 2-state comparable (no x/z by construction)
    design: SDesign
    tb: STb


# --------------------------------------------------------------- helpers

LOGIC4 = "01xz"
TB_NAME = "fz_tb"
FIRST_NS = 2
TIME_CLASSES = ("c0", "off", "c2p", "c2n", "dv")


def vec(w, signed=False, bit=False):
    return SvT(w, signed, bit, False)


def width(t):
    if isinstance(t, SvT):
        return t.w
    if isinstance(t, SvStruct):
        return sum(width(f.t) for f in t.fields)
    raise TypeError(t)


def as_vec(t):
    """The packed vector a name of type t reads as."""
    if isinstance(t, SvT):
        return t
    if isinstance(t, SvStruct):
        return SvT(width(t), False, all(f.t.bit for f in t.fields), False)
    raise TypeError(t)


ARITH = ("+", "-", "*", "/", "%")
BITW = ("&", "|", "^", "~^")
CMP = ("==", "!=", "===", "!==", "<", "<=", ">", ">=")
LOGIC_OPS = ("&&", "||")
SHIFTS = ("<<", ">>", "<<<", ">>>")
REDUCE = ("&", "|", "^", "~&", "~|", "~^", "!")


def bin_type(op, ta, tb):
    """Self-determined result type of a binary operator (LRM table 11-21)."""
    if op in CMP or op in LOGIC_OPS:
        return SvT(1, False, ta.bit and tb.bit)
    if op in SHIFTS:
        return SvT(ta.w, ta.signed, ta.bit and tb.bit)
    bit = ta.bit and tb.bit and op not in ("/", "%")
    return SvT(max(ta.w, tb.w), ta.signed and tb.signed, bit)


def walk_items(items):
    for it in items:
        yield it
        if isinstance(it, SGenFor):
            yield from walk_items(it.items)
        elif isinstance(it, SGenIf):
            yield from walk_items(it.then)
            yield from walk_items(it.els)


def expr_reads(e, out=None):
    """Names read by an expression (signals and memories)."""
    if out is None:
        out = set()
    if isinstance(e, SRef):
        out.add(e.name)
    elif isinstance(e, SMsel):
        out.add(e.mem)
        expr_reads(e.idx, out)
    elif isinstance(e, (SConst, SGVar, SIdx)) or e is None or \
            isinstance(e, int):
        pass
    elif isinstance(e, SBsel):
        expr_reads(e.base, out)
        expr_reads(e.idx, out)
    elif isinstance(e, SPsel):
        expr_reads(e.base, out)
    elif isinstance(e, SIpsel):
        expr_reads(e.base, out)
        expr_reads(e.start, out)
    elif isinstance(e, SFsel):
        expr_reads(e.base, out)
    elif isinstance(e, SCat):
        for p in e.parts:
            expr_reads(p, out)
    elif isinstance(e, (SRep, SUn, SCast, SSvaFn)):
        expr_reads(e.a, out)
    elif isinstance(e, SBin):
        expr_reads(e.a, out)
        expr_reads(e.b, out)
    elif isinstance(e, SCond):
        expr_reads(e.c, out)
        expr_reads(e.a, out)
        expr_reads(e.b, out)
    else:
        raise IRError("unknown expression %r" % (e,))
    return out


def target_name(tg):
    if isinstance(tg, SRef):
        return tg.name
    if isinstance(tg, SMsel):
        return tg.mem
    if isinstance(tg, (SBsel, SPsel, SIpsel, SFsel)):
        return target_name(tg.base)
    raise IRError("bad target %r" % (tg,))


def target_reads(tg, out):
    """Names read by the index expressions of a target."""
    if isinstance(tg, SMsel):
        expr_reads(tg.idx, out)
    elif isinstance(tg, SBsel):
        expr_reads(tg.idx, out)
    elif isinstance(tg, SIpsel):
        expr_reads(tg.start, out)


def stmts_rw(stmts, reads, writes):
    for s in stmts:
        if isinstance(s, SAsg):
            writes.add(target_name(s.target))
            target_reads(s.target, reads)
            expr_reads(s.value, reads)
        elif isinstance(s, SDisplay):
            for a in s.args:
                expr_reads(a, reads)
        elif isinstance(s, SImmAssert):
            expr_reads(s.cond, reads)
            stmts_rw(s.pass_body or [], reads, writes)
            stmts_rw(s.fail_body or [], reads, writes)
        elif isinstance(s, SIf):
            expr_reads(s.cond, reads)
            stmts_rw(s.then, reads, writes)
            stmts_rw(s.els or [], reads, writes)
        elif isinstance(s, SCase):
            expr_reads(s.sel, reads)
            for it in s.items:
                stmts_rw(it.body, reads, writes)
            stmts_rw(s.default or [], reads, writes)
        else:
            raise IRError("unknown statement %r" % (s,))
    return reads, writes


def item_rw(it):
    """(reads, writes) of one module item (instances excluded)."""
    reads, writes = set(), set()
    if isinstance(it, SAssign):
        writes.add(target_name(it.target))
        target_reads(it.target, reads)
        expr_reads(it.value, reads)
    elif isinstance(it, (SComb, SFF)):
        stmts_rw(it.body, reads, writes)
        if isinstance(it, SFF) and it.reset:
            stmts_rw(it.reset.body, reads, writes)
            reads.add(it.reset.signal)
        locs = {l.name for l in it.locals}
        reads -= locs
        writes -= locs
    elif isinstance(it, SAssertProp):
        reads.add(it.clock)
        if it.disable is not None:
            expr_reads(it.disable, reads)
        if it.ante is not None:
            expr_reads(it.ante, reads)
        if it.mid is not None:
            expr_reads(it.mid, reads)
        expr_reads(it.conseq, reads)
        stmts_rw(it.pass_body or [], reads, writes)
        stmts_rw(it.fail_body or [], reads, writes)
    elif isinstance(it, SInit):
        stmts_rw(it.body, reads, writes)
    return reads, writes


# ----------------------------------------------------------------- check


class _Check:
    def __init__(self):
        self.errs = []

    def err(self, where, msg):
        self.errs.append("%s: %s" % (where, msg))

    def ty(self, where, t):
        if isinstance(t, SvT):
            if not 1 <= t.w <= 1024 or (t.scalar and t.w != 1):
                self.err(where, "bad vector type %r" % (t,))
        elif isinstance(t, SvStruct):
            for f in t.fields:
                self.ty(where, f.t)
        elif isinstance(t, SvMem):
            self.ty(where, t.elem)
            if t.depth < 1:
                self.err(where, "bad memory depth")
        else:
            self.err(where, "bad type %r" % (t,))

    def const_ok(self, where, t, v):
        if not isinstance(v, str) or len(v) != t.w or \
           any(c not in LOGIC4 for c in v):
            self.err(where, "bad constant %r for width %d" % (v, t.w))
        elif t.bit and any(c in "xz" for c in v):
            self.err(where, "x/z constant of a 2-state type")

    SVA_FNS = ("$rose", "$fell", "$stable", "$changed", "$isunknown", "$past")
    SVA_OPS = ("", "|->", "|=>", "##1|->", "|->##1")

    def expr(self, where, e, env, gvars, sva_ok=False):
        t = self._expr(where, e, env, gvars, sva_ok)
        if t is not None and getattr(e, "t", None) != t:
            self.err(where, "type of %s is %r, recorded %r" %
                     (e.KIND, t, getattr(e, "t", None)))
        return t

    def _idx(self, where, i, env, gvars, sva_ok=False):
        if isinstance(i, SGVar):
            if i.var not in gvars:
                self.err(where, "generate variable %s out of scope" % i.var)
            return None
        return self.expr(where, i, env, gvars, sva_ok)

    def _expr(self, where, e, env, gvars, sva_ok=False):
        if isinstance(e, SRef):
            if e.name not in env or isinstance(env[e.name], SvMem):
                self.err(where, "unknown name %s" % e.name)
                return None
            return as_vec(env[e.name])
        if isinstance(e, SConst):
            self.const_ok(where, e.t, e.value)
            return e.t
        if isinstance(e, SGVar):
            if e.var not in gvars:
                self.err(where, "generate variable out of scope")
            return SvT(32, True, True)
        if isinstance(e, SIdx):
            if not isinstance(e.value, int) or e.value < 0:
                self.err(where, "bad index constant")
            return SvT(32, True, True)
        if isinstance(e, SBsel):
            bt = self.expr(where, e.base, env, gvars)
            self._idx(where, e.idx, env, gvars)
            if isinstance(e.idx, SIdx) and bt and e.idx.value >= bt.w:
                self.err(where, "constant bit select out of range")
            return SvT(1, False, bt.bit if bt else False)
        if isinstance(e, SPsel):
            bt = self.expr(where, e.base, env, gvars)
            if bt and not (0 <= e.lo <= e.hi < bt.w):
                self.err(where, "part select [%d:%d] of %d bits" %
                         (e.hi, e.lo, bt.w))
            return SvT(e.hi - e.lo + 1, False, bt.bit if bt else False)
        if isinstance(e, SIpsel):
            bt = self.expr(where, e.base, env, gvars)
            self._idx(where, e.start, env, gvars)
            if isinstance(e.start, SIdx) and bt:
                s = e.start.value
                lo = s - e.width + 1 if e.down else s
                if lo < 0 or lo + e.width > bt.w:
                    self.err(where, "constant indexed select out of range")
            return SvT(e.width, False, bt.bit if bt else False)
        if isinstance(e, SFsel):
            st = env.get(getattr(e.base, "name", None))
            self.expr(where, e.base, env, gvars)
            if not isinstance(st, SvStruct):
                self.err(where, "field select of a non-struct")
                return None
            f = [x for x in st.fields if x.name == e.field]
            if not f:
                self.err(where, "no field %s" % e.field)
                return None
            return f[0].t
        if isinstance(e, SMsel):
            mt = env.get(e.mem)
            if not isinstance(mt, SvMem):
                self.err(where, "%s is not a memory" % e.mem)
                return None
            self.expr(where, e.idx, env, gvars)
            return mt.elem
        if isinstance(e, SCat):
            ts = [self.expr(where, p, env, gvars, sva_ok) for p in e.parts]
            if None in ts or not ts:
                return None
            return SvT(sum(t.w for t in ts), False, all(t.bit for t in ts))
        if isinstance(e, SRep):
            t = self.expr(where, e.a, env, gvars, sva_ok)
            if e.n < 1 or t is None:
                self.err(where, "bad replication")
                return None
            return SvT(e.n * t.w, False, t.bit)
        if isinstance(e, SUn):
            t = self.expr(where, e.a, env, gvars, sva_ok)
            if t is None:
                return None
            if e.op in ("~", "-"):
                return t
            if e.op in REDUCE:
                return SvT(1, False, t.bit)
            self.err(where, "unknown unary %s" % e.op)
            return None
        if isinstance(e, SBin):
            ta = self.expr(where, e.a, env, gvars, sva_ok)
            tb = self.expr(where, e.b, env, gvars, sva_ok)
            if ta is None or tb is None:
                return None
            if e.op not in ARITH + BITW + CMP + LOGIC_OPS + SHIFTS:
                self.err(where, "unknown binary %s" % e.op)
            return bin_type(e.op, ta, tb)
        if isinstance(e, SCond):
            self.expr(where, e.c, env, gvars, sva_ok)
            ta = self.expr(where, e.a, env, gvars, sva_ok)
            tb = self.expr(where, e.b, env, gvars, sva_ok)
            if ta is None or tb is None:
                return None
            return SvT(max(ta.w, tb.w), ta.signed and tb.signed,
                       ta.bit and tb.bit)
        if isinstance(e, SCast):
            t = self.expr(where, e.a, env, gvars, sva_ok)
            if t is None:
                return None
            if e.kind == "signed":
                return SvT(t.w, True, t.bit)
            if e.kind == "unsigned":
                return SvT(t.w, False, t.bit)
            if e.kind == "size":
                return SvT(e.t.w, t.signed, t.bit)
            self.err(where, "bad cast")
            return None
        if isinstance(e, SSvaFn):
            if e.fn not in self.SVA_FNS:
                self.err(where, "unknown sva fn %s" % e.fn)
                return None
            if e.fn != "$isunknown" and not sva_ok:
                self.err(where, "%s outside concurrent assertion" % e.fn)
            t = self.expr(where, e.a, env, gvars, False)
            if t is None:
                return None
            if e.fn == "$past":
                if not isinstance(e.ticks, int) or e.ticks < 0:
                    self.err(where, "bad $past ticks %r" % (e.ticks,))
                return t
            if e.ticks != 0:
                self.err(where, "ticks only valid for $past")
            return SvT(1, False, True)
        self.err(where, "unknown expression %r" % (e,))
        return None

    def target(self, where, tg, env, gvars, mem_ok):
        if isinstance(tg, SMsel):
            if not mem_ok:
                self.err(where, "memory write outside a flip-flop")
            self.expr(where, tg, env, gvars)
            return
        if isinstance(tg, (SRef, SBsel, SPsel, SIpsel, SFsel)):
            base = tg
            while not isinstance(base, SRef):
                base = base.base
            if isinstance(env.get(base.name), SvMem):
                self.err(where, "memory as a whole is written")
            self.expr(where, tg, env, gvars)
            return
        self.err(where, "bad target %r" % (tg,))

    def stmts(self, where, ss, env, mem_ok, nba_ok):
        for s in ss:
            if isinstance(s, SAsg):
                self.target(where, s.target, env, (), mem_ok)
                self.expr(where, s.value, env, ())
                if s.nba and not nba_ok:
                    self.err(where, "non-blocking assignment here")
            elif isinstance(s, SDisplay):
                if s.kind not in ("display", "error", "warning"):
                    self.err(where, "bad display kind %r" % (s.kind,))
                for a in s.args:
                    self.expr(where, a, env, ())
            elif isinstance(s, SImmAssert):
                self.expr(where, s.cond, env, ())
                self.stmts(where, s.pass_body or [], env, mem_ok, nba_ok)
                self.stmts(where, s.fail_body or [], env, mem_ok, nba_ok)
            elif isinstance(s, SIf):
                self.expr(where, s.cond, env, ())
                self.stmts(where, s.then, env, mem_ok, nba_ok)
                self.stmts(where, s.els or [], env, mem_ok, nba_ok)
            elif isinstance(s, SCase):
                st = self.expr(where, s.sel, env, ())
                if s.kind not in ("case", "casez") or \
                   s.qual not in ("", "unique", "unique0", "priority"):
                    self.err(where, "bad case kind")
                seen = set()
                for it in s.items:
                    for lab in it.labels:
                        ok = "01xz?" if s.kind == "casez" else "01xz"
                        if st and (len(lab) != st.w or
                                   any(c not in ok for c in lab)):
                            self.err(where, "bad case label %r" % lab)
                        if lab in seen:
                            self.err(where, "duplicate case label")
                        seen.add(lab)
                    self.stmts(where, it.body, env, mem_ok, nba_ok)
                self.stmts(where, s.default or [], env, mem_ok, nba_ok)
            else:
                self.err(where, "unknown statement %r" % (s,))

    def module(self, m, mods):
        where = m.name
        env, sig = {}, {}
        names = set()

        def decl(n, t):
            if not ir.legal_ident(n) or n in names:
                self.err(where, "bad or duplicate name %s" % n)
            names.add(n)
            env[n] = t

        for td in m.typedefs:
            self.ty(where, td)
        for p in m.ports:
            if p.dir not in ("in", "out"):
                self.err(where, "bad port direction")
            self.ty(where, p.t)
            decl(p.name, p.t)
        for lp in m.lparams + m.params:
            decl(lp.name, SvT(32, True, True))
        for s in m.signals:
            if s.name not in env:
                self.ty(where, s.t)
                decl(s.name, s.t)
            sig[s.name] = s
            if any(c not in TIME_CLASSES for c in s.times):
                self.err(where, "bad time class on %s" % s.name)
        for p in m.ports:
            if p.name not in sig:
                self.err(where, "port %s has no signal record" % p.name)
        if m.raw:
            if m.items:
                self.err(where, "raw module with items")
            return
        drivers = {}
        slice_drivers = {}

        def drive(n, what, slices=None):
            if n not in env:
                self.err(where, "%s drives unknown %s" % (what, n))
                return
            if slices:
                if n in drivers:
                    self.err(where, "%s has two drivers (%s, %s)" %
                             (n, drivers[n], what))
                    return
                prev = slice_drivers.setdefault(n, [])
                for lo, hi in slices:
                    for plo, phi, pwhat in prev:
                        if not (hi < plo or lo > phi):
                            self.err(where, "%s has two drivers (%s, %s)" %
                                     (n, pwhat, what))
                            return
                for lo, hi in slices:
                    prev.append((lo, hi, what))
                return
            if n in drivers or n in slice_drivers:
                old = drivers.get(n) or slice_drivers[n][0][2]
                self.err(where, "%s has two drivers (%s, %s)" %
                         (n, old, what))
            drivers[n] = what

        lpar = {lp.name for lp in m.lparams + m.params}
        items = list(m.items)
        for it in items:
            self.item(where, it, env, sig, drive, mods, lpar, ())
        for p in m.ports:
            if p.dir == "out" and p.name not in drivers and p.name not in slice_drivers:
                self.err(where, "output %s not driven" % p.name)
            if p.dir == "in" and (p.name in drivers or p.name in slice_drivers):
                self.err(where, "input %s driven" % p.name)

    def _rank_rule(self, where, it, reads, writes, sig, star):
        for w in writes:
            ws = sig.get(w)
            if ws is None:
                continue
            for r in reads:
                rs = sig.get(r)
                if rs is None or rs.kind in ("reg", "mem", "clk", "gen"):
                    continue
                if rs.rank >= ws.rank:
                    self.err(where, "%s reads %s of rank %d >= %d" %
                             (it.label, r, rs.rank, ws.rank))
            if star:
                for r in reads:
                    rs = sig.get(r)
                    if rs is not None and not rs.quiet:
                        self.err(where, "always @* %s reads %s, which has "
                                 "an event at time 0" % (it.label, r))
                if not ws.quiet:
                    self.err(where, "@* output %s not marked quiet" % w)

    def item(self, where, it, env, sig, drive, mods, lpar, gvars):
        if isinstance(it, SAssign):
            self.target(where, it.target, env, gvars, False)
            self.expr(where, it.value, env, gvars)
            r, w = item_rw(it)
            if not gvars:
                for n in w:
                    drive(n, it.label)
            self._rank_rule(where, it, r, w, sig, False)
        elif isinstance(it, SComb):
            locs = dict(env)
            for l in it.locals:
                locs[l.name] = l.t
            self.stmts(where, it.body, locs, False, it.star)
            r, w = item_rw(it)
            for n in w:
                drive(n, it.label)
            self._rank_rule(where, it, r, w, sig, it.star)
            # every written name has a default assignment first (no latch)
            first = set()
            for s in it.body:
                if isinstance(s, SAsg) and isinstance(s.target, SRef):
                    first.add(s.target.name)
                else:
                    break
            for n in w:
                if n not in first:
                    self.err(where, "%s: %s has no default assignment" %
                             (it.label, n))
        elif isinstance(it, SFF):
            if it.edge not in ("pos", "neg"):
                self.err(where, "bad edge")
            cs = sig.get(it.clock)
            if cs is None or cs.kind not in ("clk", "gen"):
                self.err(where, "%s: clock %s is not a clock" %
                         (it.label, it.clock))
            elif it.clock_bit is not None:
                if not isinstance(cs.t, SvT) or not (0 <= it.clock_bit < cs.t.w):
                    self.err(where, "%s: clock bit %r out of range for %s" %
                             (it.label, it.clock_bit, it.clock))
            locs = dict(env)
            for l in it.locals:
                locs[l.name] = l.t
            self.stmts(where, it.body, locs, True, True)
            if it.reset:
                self.stmts(where, it.reset.body, locs, True, True)
                for s in it.reset.body:
                    if isinstance(s, SAsg) and expr_reads(s.value):
                        self.err(where, "reset value is not constant")
            r, w = item_rw(it)
            for n in w:
                sl = self._const_slices_of(it, n)
                drive(n, it.label, sl)
            dom = self.domain(it, sig)
            for n in w:
                s = sig.get(n)
                if s is not None and s.kind not in ("reg", "mem", "gen"):
                    self.err(where, "%s written by a flip-flop is %s" %
                             (n, s.kind))
            if dom == "dv":
                for n in r:
                    s = sig.get(n)
                    if s is not None and "c2p" in s.times and n not in w:
                        self.err(where, "%s (derived clock) reads %s, which "
                                 "changes at the clk2 edge" % (it.label, n))
        elif isinstance(it, SInst):
            child = mods.get(it.module)
            if child is None:
                self.err(where, "unknown module %s" % it.module)
                return
            formals = {p.name: p for p in child.ports}
            known = {lp.name for lp in child.params}
            for lp in it.params:
                if lp.name not in known:
                    self.err(where, "%s: %s is not a parameter of %s" %
                             (it.label, lp.name, it.module))
            if len({lp.name for lp in it.params}) != len(it.params):
                self.err(where, "%s: parameter overridden twice" % it.label)
            seen = set()
            for pm in it.ports:
                p = formals.get(pm.formal)
                if p is None or pm.formal in seen:
                    self.err(where, "bad port map %s" % pm.formal)
                    continue
                seen.add(pm.formal)
                names = pm_names(pm)
                if any(n not in env for n in names) or \
                   len(set(names)) != len(names):
                    self.err(where, "unknown actual %s" % pm.actual)
                    continue
                if len(names) == 1:
                    if as_vec(env[names[0]]) != as_vec(p.t):
                        self.err(where, "port %s type mismatch" % pm.formal)
                elif sum(as_vec(env[n]).w for n in names) != as_vec(p.t).w \
                        or any(as_vec(env[n]).w != 1 for n in names):
                    self.err(where, "port %s type mismatch" % pm.formal)
                for n in names:
                    if p.dir == "out":
                        drive(n, it.label)
                    self.port_facts(where, it, p, sig.get(n),
                                    {s.name: s for s in child.signals}
                                    .get(p.name))
            if seen != set(formals):
                self.err(where, "%s: ports not all mapped" % it.label)
        elif isinstance(it, SGenFor):
            tgt = set()
            for sub in it.items:
                if not isinstance(sub, SAssign) or \
                   not isinstance(sub.target, SBsel) or \
                   not isinstance(sub.target.idx, SGVar):
                    self.err(where, "generate-for item must assign a bit")
                    continue
                self.item(where, sub, env, sig, drive, mods, lpar,
                          gvars + (it.var,))
                n = target_name(sub.target)
                tgt.add(n)
                s = sig.get(n)
                if s is None or not s.net or as_vec(s.t).w != it.n:
                    self.err(where, "generate-for target %s is not a net of "
                             "%d bits" % (n, it.n))
                g = sub.target.idx
                if (g.mul, g.add) != (1, 0):
                    self.err(where, "generate-for target index not the var")
            for n in tgt:
                drive(n, it.label)
        elif isinstance(it, SGenIf):
            if it.param not in lpar or it.op not in ("<", ">", "==", "!="):
                self.err(where, "bad generate-if condition")
            ws = []
            for arm in (it.then, it.els):
                w = set()
                for sub in arm:
                    if isinstance(sub, (SInst, SGenFor, SGenIf)):
                        self.err(where, "nested generate in generate-if")
                        continue
                    self.item(where, sub, env, sig, lambda n, x: None, mods,
                              lpar, gvars)
                    w |= item_rw(sub)[1]
                ws.append(w)
            if ws[0] != ws[1]:
                self.err(where, "generate-if arms drive different names")
            for n in ws[0]:
                drive(n, it.label)
        elif isinstance(it, SMonitor):
            if it.signal not in env or isinstance(env[it.signal], SvMem):
                self.err(where, "monitor of unknown %s" % it.signal)
        elif isinstance(it, SAssertProp):
            if it.kind not in ("assert", "assume", "cover"):
                self.err(where, "bad assertion kind %r" % (it.kind,))
            if it.edge not in ("pos", "neg"):
                self.err(where, "bad edge")
            cs = sig.get(it.clock)
            if cs is None or cs.kind not in ("clk", "gen"):
                self.err(where, "%s: clock %s is not a clock" %
                         (it.label, it.clock))
            if it.op not in self.SVA_OPS:
                self.err(where, "%s: bad property op %r" % (it.label, it.op))
            if it.disable is not None:
                self.expr(where, it.disable, env, (), False)
            if it.op:
                if it.ante is None:
                    self.err(where, "%s: missing antecedent" % it.label)
                else:
                    self.expr(where, it.ante, env, (), True)
            if it.op == "##1|->":
                if it.mid is None:
                    self.err(where, "%s: missing mid expression" % it.label)
                else:
                    self.expr(where, it.mid, env, (), True)
            self.expr(where, it.conseq, env, (), True)
            self.stmts(where, it.pass_body or [], env, False, False)
            self.stmts(where, it.fail_body or [], env, False, False)
            r, w = item_rw(it)
            if w:
                self.err(where, "%s: concurrent assertion writes state" %
                         it.label)
            if self.domain(it, sig) == "dv":
                for n in r:
                    s = sig.get(n)
                    if s is not None and "c2p" in s.times:
                        self.err(where, "%s (derived clock) reads %s, which "
                                 "changes at the clk2 edge" % (it.label, n))
        elif isinstance(it, SInit):
            self.stmts(where, it.body, env, False, False)
            for s in it.body:
                if not isinstance(s, SAsg) or s.nba or expr_reads(s.value):
                    self.err(where, "%s: initial statement must be const blocking assign"
                             % it.label)
                else:
                    tn = target_name(s.target)
                    sg = sig.get(tn)
                    if sg is None or sg.kind != "reg":
                        self.err(where, "%s: initial target %s is not a reg" %
                                 (it.label, tn))
        else:
            self.err(where, "unknown item %r" % (it,))

    @staticmethod
    def _const_slices_of(it, name):
        """Return list of (lo, hi) if every write to `name` in SFF `it` is a
        constant part/bit select, else None."""
        slices = []
        whole = [False]

        def walk(ss):
            for s in ss:
                if isinstance(s, SAsg):
                    if target_name(s.target) != name:
                        continue
                    tg = s.target
                    if isinstance(tg, SPsel) and isinstance(tg.base, SRef):
                        slices.append((tg.lo, tg.hi))
                    elif isinstance(tg, SBsel) and isinstance(tg.base, SRef) \
                            and isinstance(tg.idx, SIdx):
                        slices.append((tg.idx.value, tg.idx.value))
                    else:
                        whole[0] = True
                elif isinstance(s, SIf):
                    walk(s.then)
                    walk(s.els or [])
                elif isinstance(s, SCase):
                    for ci in s.items:
                        walk(ci.body)
                    walk(s.default or [])
                elif isinstance(s, SImmAssert):
                    walk(s.pass_body or [])
                    walk(s.fail_body or [])

        walk(it.body)
        if it.reset:
            walk(it.reset.body)
        if whole[0] or not slices:
            return None
        return slices

    def port_facts(self, where, it, p, outer, inner):
        """Rank, quiet flag and change times agree across a port: the
        driving side's facts must be covered by the reading side's."""
        if outer is None or inner is None:
            self.err(where, "%s: no signal record for port %s" %
                     (it.label, p.name))
            return
        src, dst = (outer, inner) if p.dir == "in" else (inner, outer)
        if dst.kind in ("clk", "gen") or src.kind in ("clk", "gen"):
            if dst.kind not in ("clk", "gen") or \
               src.kind not in ("clk", "gen"):
                self.err(where, "%s: clock port %s mixed with data" %
                         (it.label, p.name))
            return
        if dst.rank < src.rank or (dst.quiet and not src.quiet) or \
           not set(src.times) <= set(dst.times):
            self.err(where, "%s: port %s facts do not match" %
                     (it.label, p.name))

    @staticmethod
    def domain(ff, sig):
        cs = sig.get(ff.clock)
        if cs is None:
            return "?"
        if cs.name == "cdiv":
            return "dv"
        if cs.name in ("clk2", "gclk"):
            return "c2p" if (ff.edge == "pos" or cs.name == "gclk") else "c2n"
        return "c0"

    def design(self, d):
        mods = {}
        for m in d.modules:
            if m.name in mods:
                self.err(m.name, "duplicate module")
            self.module(m, mods)
            mods[m.name] = m
        if d.top not in mods:
            self.err("design", "no top module %s" % d.top)
        return mods

    def tb(self, tb, top):
        if tb.period_ns % 20 or tb.cycles < 1:
            self.err("tb", "period must be a multiple of 20 ns")
        ports = {p.name: p for p in top.ports}
        seen = set()
        for c in tb.clocks:
            if c.port not in ports:
                self.err("tb", "clock %s is not a port" % c.port)
            seen.add(c.port)
            if c.port == "clk":
                if (c.half_ns, c.phase_ns) != (tb.period_ns // 2,
                                               tb.period_ns // 2):
                    self.err("tb", "clk must be the main clock")
            elif c.half_ns % 10 or c.phase_ns % 10 != 5:
                self.err("tb", "clock %s may meet clk or input edges" %
                         c.port)
        if tb.reset:
            seen.add(tb.reset.port)
            ts = [tb.reset.assert_ns, tb.reset.release_ns]
            if tb.reset.xz_ns:
                if tb.reset.xz_val not in ("x", "z") \
                        or tb.reset.xz_end_val not in ("0", "1") \
                        or tb.reset.xz_ns <= tb.reset.release_ns \
                        or tb.reset.xz_end_ns <= tb.reset.xz_ns:
                    self.err("tb", "bad reset x/z schedule")
                ts += [tb.reset.xz_ns, tb.reset.xz_end_ns]
                if tb.reset.xz_rel_ns:
                    if tb.reset.xz_rel_ns <= tb.reset.xz_end_ns:
                        self.err("tb", "bad reset x/z release time")
                    ts.append(tb.reset.xz_rel_ns)
            for t in ts:
                if t % 10 in (0, 5, 9):
                    self.err("tb", "reset edge on a clock or sampler time")
        for i in tb.inputs:
            p = ports.get(i.port)
            if p is None or p.dir != "in":
                self.err("tb", "input %s is not an input port" % i.port)
                continue
            seen.add(i.port)
            if i.mode not in ("fall", "rise", "offset"):
                self.err("tb", "bad input mode")
            if i.mode == "offset" and i.offset_ns not in OFFSETS:
                self.err("tb", "offset %d may meet an edge" % i.offset_ns)
            if len(i.values) != tb.cycles:
                self.err("tb", "input %s has %d values" %
                         (i.port, len(i.values)))
            w = width(p.t)
            for v in i.values:
                if len(v) != w or any(c not in LOGIC4 for c in v):
                    self.err("tb", "bad value %r for %s" % (v, i.port))
            if i.values and any(c in "xz" for c in i.values[0]):
                self.err("tb", "first value of %s has x/z" % i.port)
        for p in top.ports:
            if p.dir == "in" and p.name not in seen:
                self.err("tb", "input port %s not driven" % p.name)


OFFSETS = (2, 3, 4, 6, 7, 8)


def errors(case):
    c = _Check()
    if not isinstance(case, SvCase):
        return ["not an SV case"]
    mods = c.design(case.design)
    top = mods.get(case.design.top)
    if top is not None:
        c.tb(case.tb, top)
    if case.clean:
        for m in case.design.modules:
            for s in m.signals:
                if s.kind == "reg" and not _has_reset(m, s.name):
                    c.err(m.name, "clean case: register %s without reset" %
                          s.name)
        for i in case.tb.inputs:
            if any(ch in "xz" for v in i.values for ch in v):
                c.err("tb", "clean case: x/z input")
        if case.tb.reset and case.tb.reset.xz_ns:
            c.err("tb", "clean case: x/z reset")
    return c.errs


def _has_reset(m, name):
    for it in walk_items(m.items):
        if isinstance(it, SFF) and it.reset:
            r, w = set(), set()
            stmts_rw(it.reset.body, r, w)
            if name in w:
                return True
            if name in item_rw(it)[1] and it.clock == "cdiv":
                return False
    return False


def check(case):
    errs = errors(case)
    if errs:
        raise IRError("\n".join(errs))


# ------------------------------------------------- port glitch (class B)


def _path_writes(stmts, name):
    """Largest number of blocking assignments to name on one path through
    stmts (two or more: the variable may take a transient value inside
    one execution of the process)."""
    n = 0
    for s in stmts:
        if isinstance(s, SAsg):
            n += int(not s.nba and target_name(s.target) == name)
        elif isinstance(s, SIf):
            n += max(_path_writes(s.then, name),
                     _path_writes(s.els or [], name))
        elif isinstance(s, SCase):
            n += max([_path_writes(it.body, name) for it in s.items] +
                     [_path_writes(s.default or [], name)])
        elif isinstance(s, SImmAssert):
            n += max(_path_writes(s.pass_body or [], name),
                     _path_writes(s.fail_body or [], name))
    return n


def port_glitch_readers(case):
    """Processes that a zero-width glitch may or may not wake (class B).

    A variable written two or more times by blocking assignments in one
    execution of a combinational process can change and change back
    without the process suspending.  A port is a continuous assignment from
    source to sink (LRM 23.3.3, 4.9.6), a process sensitive to its source
    (LRM 4.9.1): when it evaluates after the writing process has suspended
    it sees the final value only and the sink has no event, while an
    implementation that interleaves (LRM 4.7) or merges the two sides
    passes the transient value on.  An `always @*` in another module that
    reads the sink is therefore woken in one legal execution and not in
    another.  It does not run at time 0 (LRM 9.4.2.2), so its first wake
    sets its outputs from their initial x and that state persists; once it
    has run, a further wake recomputes the same values from the same final
    inputs (always_comb runs at time 0, so it never differs this way).
    Returns "module.label" of every such reader, sorted; empty when the
    case has none."""
    if not isinstance(case, SvCase):
        return []
    mods = {m.name: m for m in case.design.modules}
    # (module, signal) that carry a possible glitch
    src = set()
    for m in case.design.modules:
        for it in walk_items(m.items):
            if isinstance(it, SComb):
                locs = {l.name for l in it.locals}
                for n in item_rw(it)[1] - locs:
                    if _path_writes(it.body, n) >= 2:
                        src.add((m.name, n))
    # across ports (both directions, module level), at least one port
    edges = {}
    for m in case.design.modules:
        for it in walk_items(m.items):
            if not isinstance(it, SInst) or it.module not in mods:
                continue
            dirs = {p.name: p.dir for p in mods[it.module].ports}
            for pm in it.ports:
              for nm in pm_names(pm):
                outer, inner = (m.name, nm), (it.module, pm.formal)
                if dirs.get(pm.formal) == "in":
                    edges.setdefault(outer, set()).add(inner)
                elif dirs.get(pm.formal) == "out":
                    edges.setdefault(inner, set()).add(outer)
    seen, work = set(), [d for s in src for d in edges.get(s, ())]
    while work:
        x = work.pop()
        if x not in seen:
            seen.add(x)
            work.extend(edges.get(x, ()))
    out = set()
    for m in case.design.modules:
        for it in walk_items(m.items):
            if isinstance(it, SComb) and it.star and \
               any((m.name, n) in seen for n in item_rw(it)[0]):
                out.add("%s.%s" % (m.name, it.label))
    return sorted(out)
