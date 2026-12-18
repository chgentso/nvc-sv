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

"""Seed + profile -> SV IR, legal and race free by construction (tier S1).

Content: continuous assignments, always_comb, always @*, always_ff and
plain always flip-flops on both edges with sync or async reset (or none),
blocking and non-blocking assignments, if / case / casez (with unique,
unique0, priority), logic and bit vectors of 1-130 bits, signed and
unsigned, arithmetic incl. * / % (x on division by zero), shifts (logical
and arithmetic), reductions, concatenation and replication, constant,
dynamic and indexed part selects (in and out of range), ?: with x
conditions, casts, packed structs, unpacked memories with read and write
ports, generate for / if, hierarchy up to three levels, a second clock, a
gated clock and a divided clock, x/z on inputs.

Timing grid (ns, see FORMAT.md "SV timing"): clk edges at times = 0 mod 10,
clk2 / gated / divided clock edges at 5 mod 10, input offsets and reset
edges at 2,3,4,6,7,8 mod 10, sampler and final dump at 9 mod 10.  No two
kinds of event share a time step except where the LRM orders them (NBA
inputs at clock edges, clocks of one source), which is what makes the
designs race free; svir.check() verifies the per-signal facts.
"""

from . import svir
from .svir import (SvT, SvField, SvStruct, SvMem, SRef, SConst, SGVar, SBsel,
                   SIdx,
                   SPsel, SIpsel, SFsel, SMsel, SCat, SRep, SUn, SBin, SCond,
                   SCast, SSvaFn, SAsg, SDisplay, SImmAssert, SIf, SItem,
                   SCase, SLocal, SSignal, SPort,
                   SAssign, SComb, SReset, SFF, SInit, SPMap, SInst, SGenFor,
                   SLParam, SGenIf, SMonitor, SAssertProp, SModule, SDesign,
                   SClock, STbReset, SInput, STb, SvCase, bin_type, as_vec)
from .ir import Observe
from .prng import Rng

GEN_VERSION = 1
MAX_W = 130
PERIOD = 20

PROFILES = {
    "default": dict(n_in=(1, 4), n_out=(1, 3), n_reg=(2, 6), n_comb=(3, 7),
                    depth=3, wide=10, children=(0, 2), hier=2, xz=30),
    "comb": dict(n_in=(2, 4), n_out=(1, 3), n_reg=(1, 3), n_comb=(6, 12),
                 depth=4, wide=8, children=(0, 1), hier=1, xz=30),
    "ff": dict(n_in=(1, 3), n_out=(1, 3), n_reg=(5, 10), n_comb=(1, 4),
               depth=3, wide=8, children=(0, 1), hier=1, xz=30),
    "wide": dict(n_in=(1, 3), n_out=(1, 3), n_reg=(2, 5), n_comb=(2, 5),
                 depth=3, wide=60, children=(0, 1), hier=1, xz=30),
    "hier": dict(n_in=(1, 3), n_out=(1, 2), n_reg=(1, 3), n_comb=(1, 4),
                 depth=2, wide=8, children=(1, 2), hier=3, xz=30),
    "xheavy": dict(n_in=(2, 4), n_out=(1, 3), n_reg=(2, 5), n_comb=(3, 6),
                   depth=3, wide=10, children=(0, 1), hier=1, xz=80),
    "ram": dict(n_in=(2, 4), n_out=(1, 3), n_reg=(1, 4), n_comb=(2, 5),
                depth=3, wide=8, children=(0, 1), hier=1, xz=30, rams=(1, 3)),
    "multiclk": dict(n_in=(1, 4), n_out=(1, 3), n_reg=(3, 8), n_comb=(2, 6),
                     depth=3, wide=8, children=(0, 2), hier=2, xz=30,
                     clocks=True),
    "tiny": dict(n_in=(1, 2), n_out=(1, 1), n_reg=(1, 2), n_comb=(1, 2),
                 depth=2, wide=5, children=(0, 0), hier=0, xz=30),
    # Whole-design optimisation stress (tier S1W, never drawn by the default
    # weights): constant tie-offs, module parameters set per instance, small
    # modules instantiated several times with differing constant ports, dead
    # logic and unread instance outputs; one clock domain
    "wdo": dict(n_in=(2, 4), n_out=(2, 4), n_reg=(2, 5), n_comb=(3, 6),
                depth=2, wide=6, children=(2, 4), hier=3, xz=15, wdo=True),
    # Time-zero events of always_comb (tier S1T, never drawn by the default
    # weights): in every module a clock net that an always_comb block drives
    # with a constant, so it changes from x when the block runs once at
    # time zero (IEEE 1800-2017 9.2.2.2), and counters clocked by it
    "t0c": dict(n_in=(1, 3), n_out=(1, 3), n_reg=(1, 3), n_comb=(2, 5),
                depth=3, wide=8, children=(0, 2), hier=2, xz=30, t0c=True),
}

PROFILE_WEIGHTS = [("default", 30), ("comb", 10), ("ff", 10), ("wide", 8),
                   ("hier", 10), ("xheavy", 8), ("ram", 10), ("multiclk", 8),
                   ("tiny", 6)]

IDX = SvT(32, True, True)       # type of constant indexes (int)

# observer profiles of the testbench: full (monitors in every module, VCD),
# sparse (sampled and final outputs), reduced (the same plus a final dump of
# a few selected internal nets, no VCD: most of the design is unobserved)
OBSERVERS = ("full", "sparse", "reduced")


def idxc(n):
    return SIdx(IDX, n)


def clog2(n):
    k = 0
    while (1 << k) < n:
        k += 1
    return k


def is_pow2(n):
    return n > 0 and n & (n - 1) == 0


class _Mod:
    def __init__(self, name, depth):
        self.name = name
        self.depth = depth
        self.ports = []
        self.typedefs = []
        self.lparams = []
        self.signals = {}       # name -> SSignal (ports included)
        self.order = []         # declaration order of non-port signals
        self.items = []
        self.counters = {}
        self.clocks = []        # clock names usable by flip-flops
        self.reset = None       # (name, level)
        self.params = []        # overridable parameters (wdo)
        self.dead = set()       # nets no live logic reads (wdo)
        self.consts = []        # (name, type) of constant-driven nets (wdo)

    def fresh(self, prefix):
        k = self.counters.get(prefix, 0)
        self.counters[prefix] = k + 1
        return "%s%d" % (prefix, k)


class SvGen:
    def __init__(self, seed, profile=None, observers=None, obs_weights=None,
                 sva=False, tier="S1"):
        self.seed = seed
        self.tier = tier
        self.sva = bool(sva)
        self.rng = Rng(seed)
        top = self.rng.fork("profile")
        self.profile = profile or top.weighted(PROFILE_WEIGHTS)
        if self.profile not in PROFILES:
            raise ValueError("unknown profile %r" % self.profile)
        self.p = PROFILES[self.profile]
        sw = self.rng.fork("swarm")
        self.clean = self.profile != "xheavy" and sw.chance(30)
        self.sw = {
            "mul": sw.chance(50), "div": sw.chance(40), "shift": sw.chance(60),
            "reduce": sw.chance(50), "cat": sw.chance(70), "cond": sw.chance(60),
            "case": sw.chance(60), "casez": sw.chance(40), "qual": sw.chance(30),
            "signed": sw.chance(70), "bit": sw.chance(35), "cast": sw.chance(40),
            "dynidx": sw.chance(60), "ipsel": sw.chance(60),
            "struct": sw.chance(40), "star": sw.chance(50),
            "nba_comb": sw.chance(20), "plain_ff": sw.chance(30),
            "negedge": sw.chance(30), "locals": sw.chance(40),
            "genfor": sw.chance(35), "genif": sw.chance(25),
            "partial": sw.chance(50), "ram": sw.chance(25) or "rams" in self.p,
            "xconst": (not self.clean) and sw.chance(30),
            "oor": (not self.clean) and sw.chance(60),
        }
        multi = self.p.get("clocks") or sw.chance(25)
        if self.p.get("wdo"):
            multi = False
        self.clk2 = multi
        self.gclk = multi and sw.chance(60)
        self.cdiv = multi and sw.chance(60)
        self.clkv_rng = Rng(seed).fork("clkv")
        self.clkv = self.clkv_rng.chance(35)
        self.core_rng = Rng(seed).fork("core_shapes")
        if self.clean or sw.chance(75):
            self.reset = ("rst", sw.choice(["1", "1", "0"]),
                          sw.choice(["sync", "async", "mixed"]))
        else:
            self.reset = None
        obs = self.rng.fork("observe")
        self.observers = observers or obs.weighted(obs_weights or
                                                   [("full", 70),
                                                    ("sparse", 30)])
        if self.observers not in OBSERVERS:
            raise ValueError("observers must be one of %s" %
                             ", ".join(OBSERVERS))
        # whole-design stress and reduced visibility have their own streams
        self.wrng = self.rng.fork("wdo") if self.p.get("wdo") else None
        self.srng = self.rng.fork("sva") if self.sva else None
        self.sva_quiet = bool(self.srng and self.srng.chance(15))
        self.deadmode = False
        # > 0 while a module that is instantiated several times (and what
        # it instantiates) is generated: a monitor prints "module.signal",
        # which would name the signals of all its instances
        self.shared = 0
        full = self.observers == "full"
        self.observe = Observe(vcd=full and obs.chance(85), monitors=full,
                               sampler=True, final=True)
        self.rank = 0
        self.n_mod = 0
        self.modules = []
        self.features = set()
        self.in_modes = {}

    # ---------------------------------------------------------- facts

    def next_rank(self):
        self.rank += 1
        return self.rank

    def width(self, rng=None):
        rng = rng or self.rng
        if rng.chance(self.p["wide"]):
            self.features.add("wide")
            return rng.range(65, MAX_W)
        lo, hi = rng.weighted([((1, 8), 45), ((9, 32), 35), ((33, 64), 20)])
        return rng.range(lo, hi)

    def vtype(self, w=None):
        rng = self.rng
        w = w or self.width()
        signed = self.sw["signed"] and rng.chance(35)
        bit = self.sw["bit"] and rng.chance(25)
        scalar = w == 1 and rng.chance(50)
        return SvT(w, signed, bit, scalar)

    def add_sig(self, m, name, t, kind, rank, quiet, times, net=False,
                init=None, port=None):
        s = SSignal(name, t, net, init, kind, rank, quiet,
                    sorted(set(times)))
        m.signals[name] = s
        if port is None:
            m.order.append(name)
        return s

    def facts(self, m, names):
        """(max rank, all quiet, union of times) of a set of names."""
        rk, q, ts = 0, True, set()
        for n in names:
            s = m.signals.get(n)
            if s is None:
                continue
            if s.kind not in ("reg", "mem", "clk", "gen"):
                rk = max(rk, s.rank)
            q = q and s.quiet
            ts |= set(s.times)
        return rk, q, ts

    # ----------------------------------------------------- expressions

    def pool(self, m, quiet=False, nodv=False, upto=None):
        """Readable data names: (name, type).  quiet: only names without
        an event at time 0; nodv: no names that change at the clk2 edge;
        upto: only combinational names of a lower rank."""
        out = []
        for n, s in m.signals.items():
            if s.kind in ("clk", "gen", "mem") or n == "rst":
                continue
            if n in m.dead and not self.deadmode:
                continue
            if quiet and not s.quiet:
                continue
            if nodv and "c2p" in s.times:
                continue
            if upto is not None and s.kind not in ("reg",) and \
               s.rank >= upto:
                continue
            out.append((n, s.t))
        return out

    def mems(self, m, quiet=False, nodv=False):
        return [(n, s.t) for n, s in m.signals.items() if s.kind == "mem"
                and not (nodv and "c2p" in s.times)]

    def const(self, t, xz=None):
        rng = self.rng
        xz = self.sw["xconst"] if xz is None else xz
        if xz and not t.bit and rng.chance(8):
            self.features.add("xconst")
            return SConst(t, rng.bits(t.w, "01xz" if rng.chance(50)
                                      else "01x"))
        k = rng.below(10)
        if k == 0:
            v = "0" * t.w
        elif k == 1:
            v = "1" * t.w
        elif k == 2 and t.w > 1:
            v = "0" * (t.w - 1) + "1"
        else:
            v = rng.bits(t.w)
        return SConst(t, v)

    def ref(self, n, t):
        return SRef(as_vec(t), n)

    def narrow(self, pl, k, lo=0, hi=None):
        """An expression of exactly k bits (unsigned) from the pool, used
        as a dynamic index.  Without a usable name: a constant, in
        [lo, hi] when hi is given (an index constant must be in range)."""
        rng = self.rng
        cands = [(n, t) for n, t in pl if svir.width(t) >= k]
        if cands and rng.chance(85):
            n, t = rng.choice(cands)
            w = svir.width(t)
            r = self.ref(n, t)
            if (w == k and not as_vec(t).signed) or as_vec(t).scalar:
                return r
            lo = rng.range(0, w - k)
            return SPsel(SvT(k, False, as_vec(t).bit), r, lo + k - 1, lo)
        if hi is not None:
            return idxc(rng.range(lo, hi))
        return self.const(SvT(k, False, False), xz=False)

    def leaf(self, m, pl, mems, gvar=None):
        rng = self.rng
        opts = []
        if pl:
            opts += [("ref", 40), ("bsel", 12), ("psel", 12)]
            if self.sw["ipsel"]:
                opts.append(("ipsel", 10))
            if any(isinstance(t, SvStruct) for _, t in pl):
                opts.append(("fsel", 15))
        if mems:
            opts.append(("msel", 18))
        opts.append(("const", 10 if opts else 1))
        k = rng.weighted(opts)
        if k == "const":
            return self.const(self.vtype(rng.range(1, 16) if rng.chance(70)
                                         else None))
        if k == "msel":
            n, t = rng.choice(mems)
            return SMsel(t.elem, n, self.addr(pl, t.depth))
        if k == "fsel":
            n, t = rng.choice([x for x in pl if isinstance(x[1], SvStruct)])
            f = rng.choice(t.fields)
            return SFsel(f.t, self.ref(n, t), f.name)
        n, t = rng.choice(pl)
        r = self.ref(n, t)
        vt = as_vec(t)
        w = vt.w
        if k == "ref" or w == 1:
            return r
        if k == "bsel":
            return SBsel(SvT(1, False, vt.bit), r, self.index(pl, w))
        if k == "psel":
            hi = rng.range(0, w - 1)
            lo = rng.range(0, hi)
            return SPsel(SvT(hi - lo + 1, False, vt.bit), r, hi, lo)
        # indexed part select
        width = rng.range(1, w)
        down = rng.chance(40)
        if self.sw["dynidx"] and rng.chance(50):
            if self.clean:
                kk = clog2(w - width + 1)
                if (1 << kk) - 1 + width > w:
                    kk -= 1
                if kk >= 1 and not down:
                    self.features.add("ipsel-dyn")
                    return SIpsel(SvT(width, False, vt.bit), r,
                                  self.narrow(pl, kk, 0, w - width), width,
                                  False)
            elif self.sw["oor"]:
                self.features.add("ipsel-oor")
                return SIpsel(SvT(width, False, vt.bit), r,
                              self.narrow(pl, rng.range(1, clog2(w) + 1),
                                          width - 1 if down else 0,
                                          w - 1 if down else w - width),
                              width, down)
        if down:
            start = rng.range(width - 1, w - 1)
        else:
            start = rng.range(0, w - width)
        return SIpsel(SvT(width, False, vt.bit), r, idxc(start), width, down)

    def index(self, pl, w):
        """Bit index into w bits: constant in range, or dynamic (out of
        range possible unless the case is clean)."""
        rng = self.rng
        if self.sw["dynidx"] and rng.chance(40):
            if self.clean:
                if is_pow2(w):
                    return self.narrow(pl, clog2(w), 0, w - 1)
            else:
                self.features.add("bsel-dyn")
                return self.narrow(pl, max(1, clog2(w) + (1 if self.sw["oor"]
                                                          else 0)), 0, w - 1)
        return idxc(rng.range(0, w - 1))

    def addr(self, pl, depth):
        k = clog2(depth) or 1
        if self.clean:
            return self.narrow(pl, k, 0, depth - 1)
        if self.sw["oor"] and self.rng.chance(30):
            self.features.add("mem-oor")
            k += 1
        return self.narrow(pl, k, 0, depth - 1)

    def expr(self, m, pl, mems, depth):
        rng = self.rng
        if depth <= 0 or rng.chance(25):
            return self.leaf(m, pl, mems)
        opts = [("bin", 40), ("un", 10)]
        if self.sw["shift"]:
            opts.append(("shift", 10))
        if self.sw["cond"]:
            opts.append(("cond", 12))
        if self.sw["cat"]:
            opts += [("cat", 10), ("rep", 3)]
        if self.sw["cast"]:
            opts.append(("cast", 6))
        k = rng.weighted(opts)
        d = depth - 1
        if k == "un":
            a = self.expr(m, pl, mems, d)
            ops = [("~", 4), ("-", 2), ("!", 1)]
            if self.sw["reduce"]:
                ops += [("&", 1), ("|", 1), ("^", 2), ("~&", 1), ("~|", 1),
                        ("~^", 1)]
            op = rng.weighted(ops)
            t = a.t if op in ("~", "-") else SvT(1, False, a.t.bit)
            return SUn(t, op, a)
        if k == "bin":
            a = self.expr(m, pl, mems, d)
            b = self.expr(m, pl, mems, d)
            ops = [("+", 8), ("-", 6), ("&", 5), ("|", 5), ("^", 5),
                   ("~^", 1), ("==", 2), ("!=", 2), ("<", 2), (">=", 2),
                   ("<=", 1), (">", 1), ("===", 1), ("!==", 1), ("&&", 1),
                   ("||", 1)]
            if self.sw["mul"]:
                ops.append(("*", 4))
            if self.sw["div"]:
                ops += [("/", 3), ("%", 2)]
            op = rng.weighted(ops)
            if op in ("/", "%"):
                self.features.add("div")
                if self.clean:
                    one = SConst(SvT(1, False, b.t.bit), "1")
                    b = SBin(bin_type("|", b.t, one.t), "|", b, one)
            if op in ("*", "/", "%") and a.t.w + b.t.w > 200:
                op = "+"
            return SBin(bin_type(op, a.t, b.t), op, a, b)
        if k == "shift":
            a = self.expr(m, pl, mems, d)
            op = rng.choice(["<<", ">>", "<<<", ">>>"])
            if rng.chance(50):
                n = self.const(SvT(rng.range(2, 8), False, False), xz=False)
            else:
                n = self.narrow(pl, rng.range(1, 7))
            self.features.add("shift")
            return SBin(bin_type(op, a.t, n.t), op, a, n)
        if k == "cond":
            c = self.expr(m, pl, mems, d)
            a = self.expr(m, pl, mems, d)
            b = self.expr(m, pl, mems, d)
            return SCond(SvT(max(a.t.w, b.t.w), a.t.signed and b.t.signed,
                             a.t.bit and b.t.bit), c, a, b)
        if k == "cat":
            parts = [self.expr(m, pl, mems, d) for _ in range(rng.range(2, 3))]
            while sum(p.t.w for p in parts) > MAX_W and len(parts) > 1:
                parts.pop()
            if len(parts) == 1:
                return parts[0]
            return SCat(SvT(sum(p.t.w for p in parts), False,
                            all(p.t.bit for p in parts)), parts)
        if k == "rep":
            a = self.expr(m, pl, mems, d)
            n = rng.range(2, 4)
            if n * a.t.w > MAX_W:
                return a
            return SRep(SvT(n * a.t.w, False, a.t.bit), n, a)
        # cast
        a = self.expr(m, pl, mems, d)
        kind = rng.choice(["signed", "unsigned", "size"])
        if kind == "size":
            w = rng.range(1, MAX_W) if rng.chance(30) else \
                max(1, a.t.w + rng.range(-4, 4))
            return SCast(SvT(min(w, MAX_W), a.t.signed, a.t.bit), "size", a)
        return SCast(SvT(a.t.w, kind == "signed", a.t.bit), kind, a)

    def cond1(self, m, pl, mems, depth):
        """A condition: mostly a comparison or a single bit."""
        rng = self.rng
        if rng.chance(50):
            a = self.expr(m, pl, mems, depth)
            b = self.expr(m, pl, mems, max(0, depth - 1))
            op = rng.choice(["==", "!=", "<", ">", "<=", ">=", "===", "!=="])
            return SBin(SvT(1, False, a.t.bit and b.t.bit), op, a, b)
        return self.expr(m, pl, mems, depth)

    # ------------------------------------------------------ statements

    def partial_target(self, m, pl, n, t):
        """A select of name n as an assignment target."""
        rng = self.rng
        r = self.ref(n, t)
        vt = as_vec(t)
        if isinstance(t, SvStruct) and rng.chance(60):
            f = rng.choice(t.fields)
            return SFsel(f.t, r, f.name)
        if vt.w == 1 or not self.sw["partial"] or rng.chance(40):
            return r
        k = rng.choice(["bsel", "psel", "ipsel"])
        if k == "bsel":
            return SBsel(SvT(1, False, vt.bit), r, self.index(pl, vt.w))
        if k == "psel":
            hi = rng.range(0, vt.w - 1)
            lo = rng.range(0, hi)
            return SPsel(SvT(hi - lo + 1, False, vt.bit), r, hi, lo)
        width = rng.range(1, vt.w)
        if not self.clean and self.sw["oor"] and rng.chance(40):
            self.features.add("write-oor")
            return SIpsel(SvT(width, False, vt.bit), r,
                          self.narrow(pl, clog2(vt.w) + 1, 0, vt.w - width),
                          width, False)
        start = rng.range(0, vt.w - width)
        return SIpsel(SvT(width, False, vt.bit), r, idxc(start), width, False)

    def body(self, m, pl, mems, targets, nba, depth, mem_tgts=()):
        """Control statements writing some of the targets."""
        rng = self.rng
        out = []
        for _ in range(rng.range(1, 3)):
            k = rng.weighted([("asg", 30), ("if", 40)] +
                             ([("case", 30)] if self.sw["case"] else []))
            if k == "asg":
                out.append(self.asg(m, pl, mems, targets, nba, mem_tgts))
            elif k == "if":
                c = self.cond1(m, pl, mems, 2)
                th = [self.asg(m, pl, mems, targets, nba, mem_tgts)
                      for _ in range(rng.range(1, 2))]
                if depth > 0 and rng.chance(30):
                    th += self.body(m, pl, mems, targets, nba, depth - 1,
                                    mem_tgts)
                el = None
                if rng.chance(60):
                    el = [self.asg(m, pl, mems, targets, nba, mem_tgts)
                          for _ in range(rng.range(1, 2))]
                out.append(SIf(c, th, el))
            else:
                out.append(self.case(m, pl, mems, targets, nba, depth,
                                     mem_tgts))
        return out

    def case(self, m, pl, mems, targets, nba, depth, mem_tgts):
        rng = self.rng
        sel = self.narrow(pl, rng.range(1, 4)) if rng.chance(60) else \
            self.expr(m, pl, mems, 1)
        if sel.t.w > 6:
            sel = SPsel(SvT(4, False, sel.t.bit), sel, 3, 0) \
                if isinstance(sel, SRef) else self.narrow(pl, 3)
        w = sel.t.w
        kind = "casez" if self.sw["casez"] and rng.chance(50) else "case"
        qual = rng.choice(["unique", "unique0", "priority"]) \
            if self.sw["qual"] and rng.chance(50) else ""
        alpha = "01?" if kind == "casez" else "01"
        if not self.clean and kind == "case" and rng.chance(15):
            alpha = "01x"
        items, seen = [], set()
        for _ in range(rng.range(1, min(5, 1 << w))):
            labs = []
            for _ in range(rng.range(1, 2)):
                lab = rng.bits(w, alpha)
                if lab not in seen:
                    seen.add(lab)
                    labs.append(lab)
            if labs:
                items.append(SItem(labs, [self.asg(m, pl, mems, targets, nba,
                                                   mem_tgts)]))
        if kind == "casez" or qual or "x" in alpha:
            self.features.add("case-" + (qual or kind))
        dflt = None
        if rng.chance(60):
            dflt = [self.asg(m, pl, mems, targets, nba, mem_tgts)]
        return SCase(kind, qual, sel, items, dflt)

    def asg(self, m, pl, mems, targets, nba, mem_tgts=()):
        rng = self.rng
        if mem_tgts and rng.chance(40):
            n, t = rng.choice(mem_tgts)
            return SAsg(SMsel(t.elem, n, self.addr(pl, t.depth)),
                        self.expr(m, pl, mems, 2), True)
        n, t = rng.choice(targets)
        tg = self.partial_target(m, pl, n, t)
        return SAsg(tg, self.expr(m, pl, mems, self.p["depth"]), nba)

    def locals_(self, m, pl, mems, blk):
        """Block-local temporaries assigned first (blocking)."""
        if not self.sw["locals"] or not self.rng.chance(50):
            return [], [], pl
        locs, stmts = [], []
        pl2 = list(pl)
        for _ in range(self.rng.range(1, 2)):
            name = m.fresh("v")
            t = self.vtype()
            e = self.expr(m, pl2, mems, self.p["depth"])
            locs.append(SLocal(name, t))
            stmts.append(SAsg(SRef(t, name), e, False))
            pl2.append((name, t))
        self.features.add("locals")
        return locs, stmts, pl2

    # ----------------------------------------------------------- items

    def new_comb(self, m, star):
        """always_comb or always @* writing 1-2 new signals."""
        rng = self.rng
        pl = self.pool(m, quiet=star)
        mems = self.mems(m) if not star else self.mems(m, quiet=True)
        if not pl:
            return
        label = m.fresh("p")
        locs, pre, pl2 = self.locals_(m, pl, mems, label)
        rd = set()
        targets = []
        for _ in range(rng.range(1, 2)):
            t = self.struct_type(m) if self.sw["struct"] and rng.chance(25) \
                else self.vtype()
            targets.append((m.fresh("s"), t))
        nba = star and self.sw["nba_comb"] and rng.chance(50)
        defaults = [SAsg(SRef(as_vec(t), n),
                         self.expr(m, pl2, mems, self.p["depth"]), nba)
                    for n, t in targets]
        body = self.body(m, pl2, mems, targets, nba, 1)
        item = SComb(label, star, locs, pre + defaults + body)
        rd = svir.item_rw(item)[0]
        rk, q, ts = self.facts(m, rd)
        r = self.next_rank()
        for n, t in targets:
            self.add_sig(m, n, t, "star" if star else "comb", r,
                         star, ts)
        m.items.append(item)
        self.features.add("star" if star else "always_comb")
        if nba:
            self.features.add("nba-comb")

    def new_assign(self, m):
        rng = self.rng
        pl = self.pool(m)
        if not pl:
            return
        t = self.struct_type(m) if self.sw["struct"] and rng.chance(15) \
            else self.vtype()
        n = m.fresh("s")
        e = self.expr(m, pl, self.mems(m), self.p["depth"])
        item = SAssign(m.fresh("a"), SRef(as_vec(t), n), e)
        rk, q, ts = self.facts(m, svir.item_rw(item)[0])
        self.add_sig(m, n, t, "comb", self.next_rank(), False, ts)
        m.items.append(item)

    def struct_type(self, m):
        if m.typedefs and self.rng.chance(50):
            return self.rng.choice(m.typedefs)
        fields = []
        for _ in range(self.rng.range(2, 4)):
            ft = self.vtype(self.rng.range(1, 24))
            ft = SvT(ft.w, ft.signed, ft.bit, False)
            fields.append(SvField(m.fresh("f"), ft))
        st = SvStruct(m.fresh("st") + "_t", fields)
        m.typedefs.append(st)
        self.features.add("struct")
        return st

    def new_genfor(self, m):
        rng = self.rng
        pl = [(n, t) for n, t in self.pool(m) if svir.width(t) >= 2]
        if not pl:
            return
        n = rng.range(2, 16)
        srcs = [(x, t) for x, t in pl if svir.width(t) >= n]
        if not srcs:
            return
        name = m.fresh("s")
        var = m.fresh("g")
        t = SvT(n, False, False)
        sub = []
        reads = set()

        def bit():
            x, xt = rng.choice(srcs)
            w = svir.width(xt)
            if rng.chance(50):
                g = SGVar(IDX, var, 1, rng.range(0, w - n))
            else:
                g = SGVar(IDX, var, -1, rng.range(n - 1, w - 1))
            reads.add(x)
            return SBsel(SvT(1, False, as_vec(xt).bit), self.ref(x, xt), g)

        a = bit()
        if rng.chance(70):
            b = bit()
            op = rng.choice(["&", "|", "^"])
            a = SBin(bin_type(op, a.t, b.t), op, a, b)
        if rng.chance(30):
            c = self.leaf(m, pl, [])
            reads |= svir.expr_reads(c)
            red = SUn(SvT(1, False, c.t.bit), "^", c)
            a = SBin(bin_type("^", a.t, red.t), "^", a, red)
        sub.append(SAssign(m.fresh("a"),
                           SBsel(SvT(1, False, False), SRef(t, name),
                                 SGVar(IDX, var, 1, 0)), a))
        rk, q, ts = self.facts(m, reads)
        self.add_sig(m, name, t, "comb", self.next_rank(), False, ts,
                     net=True)
        m.items.append(SGenFor(m.fresh("gf"), var, n, sub))
        self.features.add("genfor")

    def new_genif(self, m):
        rng = self.rng
        pl = self.pool(m)
        if not pl:
            return
        if self.wrng is not None and m.params and self.wrng.chance(60):
            lp = self.wrng.choice(m.params)     # set per instance
        else:
            lp = SLParam("lp%d" % len(m.lparams), rng.range(0, 9))
            m.lparams.append(lp)
        t = self.vtype()
        n = m.fresh("s")
        arms = []
        for _ in range(2):
            e = self.expr(m, pl, self.mems(m), self.p["depth"])
            arms.append([SAssign(m.fresh("a"), SRef(t, n), e)])
        item = SGenIf(m.fresh("gi"), lp.name, rng.choice(["<", ">", "==",
                                                          "!="]),
                      rng.range(0, 9), arms[0], arms[1])
        reads = set()
        for arm in arms:
            reads |= svir.item_rw(arm[0])[0]
        rk, q, ts = self.facts(m, reads)
        self.add_sig(m, n, t, "comb", self.next_rank(), False, ts)
        m.items.append(item)
        self.features.add("genif")

    def plan_regs(self, m, n):
        """Declare n registers with a clock domain each; returns groups
        [(clock, edge, [(name, type)])]."""
        rng = self.rng
        groups = []
        left = n
        while left > 0:
            k = min(left, rng.range(1, 3))
            left -= k
            clock = rng.choice(m.clocks)
            edge = "pos"
            if clock in ("clk", "clk2") and self.sw["negedge"] and \
               rng.chance(30):
                edge = "neg"
            regs = []
            for _ in range(k):
                t = self.struct_type(m) if self.sw["struct"] and \
                    rng.chance(15) else self.vtype()
                regs.append((m.fresh("r"), t))
            groups.append([clock, edge, regs, None])
        for g in groups:
            g[3] = self.reset_kind(m, g[0])
            for name, t in g[2]:
                self.add_sig(m, name, t, "reg", 0, True,
                             self.domain_times(g[0], g[1], g[3]))
        return groups

    def reset_kind(self, m, clock):
        if m.reset is None:
            return None
        kind = self.reset[2]
        if self.clean and clock != "clk":
            return "async"
        if not self.clean and self.rng.chance(15):
            return None
        if kind == "mixed":
            return self.rng.choice(["sync", "async"])
        return kind

    @staticmethod
    def domain_times(clock, edge, reset):
        if clock == "cdiv":
            t = {"dv"}
        elif clock == "gclk":
            t = {"c2p"}
        elif clock == "clk2":
            t = {"c2p" if edge == "pos" else "c2n"}
        else:
            t = {"c0"}
        if reset == "async":
            t.add("off")
        return t

    def make_ff(self, m, clock, edge, regs, reset):
        rng = self.rng
        nodv = clock == "cdiv"
        pl = self.pool(m, nodv=nodv)
        mems = self.mems(m, nodv=nodv)
        label = m.fresh("p")
        locs, pre, pl2 = self.locals_(m, pl, mems, label)
        targets = [(n, t) for n, t in regs]
        body = pre + self.body(m, pl2, mems, targets, True, 1)
        rst = None
        if reset:
            rn, lvl = m.reset
            rb = [SAsg(SRef(as_vec(t), n), self.const(as_vec(t), xz=False),
                       True) for n, t in regs]
            if reset == "async" and len(rb) >= 2 and not self.clean \
                    and self.core_rng.chance(30):
                rb.pop(self.core_rng.below(len(rb)))
                self.features.add("arst-else-only")
            rst = SReset(rn, lvl, reset == "async", rb)
            self.features.add("reset-" + reset)
        plain = self.sw["plain_ff"] and rng.chance(40)
        clk_name = clock
        clk_bit = None
        if clock == "clk" and "clkv" in m.signals and self.clkv_rng.chance(40):
            clk_name = "clkv"
            clk_bit = self.clkv_rng.choice([0, 2])
            self.features.add("clk-bsel")
        m.items.append(SFF(label, clk_name, edge, rst, locs, body, plain,
                           clk_bit))
        if edge == "neg":
            self.features.add("negedge")
        if clock != "clk":
            self.features.add("clock-" + clock)

    def new_ram(self, m):
        rng = self.rng
        pl = self.pool(m)
        if not pl:
            return
        w = self.width() if rng.chance(30) else rng.range(1, 16)
        depth = rng.choice([2, 4, 8, 16, 32]) if self.clean or rng.chance(60) \
            else rng.range(3, 40)
        elem = SvT(w, self.sw["signed"] and rng.chance(30),
                   self.sw["bit"] and rng.chance(25))
        init = None
        if self.clean or rng.chance(40):
            init = rng.bits(w) if rng.chance(30) else "0" * w
        name = m.fresh("mem")
        clock = rng.choice(m.clocks)
        times = self.domain_times(clock, "pos", None)
        s = SSignal(name, SvMem(elem, depth, init), False, None, "mem", 0,
                    True, sorted(times))
        nodv = clock == "cdiv"
        wpl = self.pool(m, nodv=nodv)
        we = self.cond1(m, wpl, [], 1)
        wr = SAsg(SMsel(elem, name, self.addr(wpl, depth)),
                  self.expr(m, wpl, self.mems(m, nodv=nodv), 2), True)
        m.signals[name] = s
        m.order.append(name)
        rs_wr = None
        wr_body = [SIf(we, [wr], None)]
        if m.reset is not None and self.reset[2] in ("async", "mixed") \
                and self.core_rng.chance(40):
            cr = self.core_rng
            rn, lvl = m.reset
            times = set(times) | {"off"}
            s.times = sorted(times)
            if depth <= 8 and cr.chance(55):
                rb_val = cr.bits(w)
                rb = [SAsg(SMsel(elem, name, idxc(j)), SConst(elem, rb_val),
                           True) for j in range(depth)]
                rs_wr = SReset(rn, lvl, True, rb)
                self.features.add("ram-arst-rst")
            else:
                t1 = SvT(1, False, False, True)
                rm = m.fresh("r")
                self.add_sig(m, rm, t1, "reg", 0, True, sorted(times))
                rs_wr = SReset(rn, lvl, True,
                               [SAsg(SRef(t1, rm), SConst(t1, "0"), True)])
                wr_body = [SAsg(SRef(t1, rm), we, True), SIf(we, [wr], None)]
                self.features.add("ram-arst-else")
        m.items.append(SFF(m.fresh("p"), clock, "pos", rs_wr, [],
                           wr_body,
                           self.sw["plain_ff"] and rng.chance(40)))
        self.features.add("ram")
        if init is not None:
            self.features.add("ram-init")
        # read ports
        for _ in range(rng.range(1, 2)):
            if rng.chance(50):
                rd = m.fresh("s")
                pl = self.pool(m)
                e = SMsel(elem, name, self.addr(pl, depth))
                item = SAssign(m.fresh("a"), SRef(elem, rd), e)
                rk, q, ts = self.facts(m, svir.item_rw(item)[0])
                self.add_sig(m, rd, elem, "comb", self.next_rank(), False, ts)
                m.items.append(item)
            else:
                rclk = rng.choice(m.clocks)
                rst = self.reset_kind(m, rclk)
                nodv = rclk == "cdiv"
                if nodv and "c2p" in times:
                    rclk, nodv = "clk", False
                    rst = self.reset_kind(m, rclk)
                rpl = self.pool(m, nodv=nodv)
                rdn = m.fresh("r")
                self.add_sig(m, rdn, elem, "reg", 0, True,
                             self.domain_times(rclk, "pos", rst))
                body = [SAsg(SRef(elem, rdn),
                             SMsel(elem, name, self.addr(rpl, depth)), True)]
                rs = None
                if rst:
                    rs = SReset(m.reset[0], m.reset[1], rst == "async",
                                [SAsg(SRef(elem, rdn),
                                      self.const(elem, xz=False), True)])
                m.items.append(SFF(m.fresh("p"), rclk, "pos", rs, [], body,
                                   False))

    def new_const_init(self, m):
        """Constant initial block + clocked updater inside a module."""
        cr = self.core_rng
        w = cr.choice([4, 8, 12, 16])
        t = SvT(w)
        name = m.fresh("r")
        rst = None
        times = ["c0"]
        if self.clean and m.reset is not None:
            rn, lvl = m.reset
            rst = SReset(rn, lvl, False,
                         [SAsg(SRef(t, name), SConst(t, cr.bits(w)), True)])
        self.add_sig(m, name, t, "reg", 0, False, times)
        istmts = [SAsg(SRef(t, name), SConst(t, cr.bits(w)), False)]
        if cr.chance(40):
            bit_i = cr.below(w)
            t1 = SvT(1)
            istmts.append(SAsg(SBsel(t1, SRef(t, name), idxc(bit_i)),
                               SConst(t1, cr.bits(1)), False))
        m.items.append(SInit(m.fresh("ini"), istmts))
        step = "0" * (w - 1) + "1"
        m.items.append(SFF(m.fresh("p"), "clk", "pos", rst, [],
                           [SAsg(SRef(t, name),
                                 SBin(t, "+", SRef(t, name), SConst(t, step)),
                                 True)], True))
        self.features.add("const-init")
        return name, t

    def new_partial_reset_vec(self, m):
        """Mixed async-reset lower slice and non-reset upper slice of one reg."""
        cr = self.core_rng
        w = cr.choice([8, 12, 16])
        mid = w // 2
        t = SvT(w)
        t_lo = SvT(mid)
        t_hi = SvT(w - mid)
        pl = self.pool(m)
        def pick_src(tw):
            cands = [(n, st) for n, st in pl if svir.width(st) >= tw]
            if cands and cr.chance(85):
                n, st = cr.choice(cands)
                sw = svir.width(st)
                ref = self.ref(n, st)
                if sw == tw and not as_vec(st).signed and not as_vec(st).scalar:
                    return ref
                lo = cr.range(0, sw - tw)
                return SPsel(SvT(tw, False, as_vec(st).bit), ref,
                             lo + tw - 1, lo)
            return SConst(SvT(tw), cr.bits(tw))
        lo_e = pick_src(mid)
        hi_e = pick_src(w - mid)
        name = m.fresh("r")
        self.add_sig(m, name, t, "reg", 0, True, ["c0", "off"])
        rn, lvl = m.reset
        lo_tgt = SPsel(t_lo, SRef(t, name), mid - 1, 0)
        hi_tgt = SPsel(t_hi, SRef(t, name), w - 1, mid)
        rst = SReset(rn, lvl, True,
                     [SAsg(lo_tgt, SConst(t_lo, cr.bits(mid)), True)])
        m.items.append(SFF(m.fresh("p"), "clk", "pos", rst, [],
                           [SAsg(lo_tgt, lo_e, True)], True))
        m.items.append(SFF(m.fresh("p"), "clk", "pos", None, [],
                           [SAsg(hi_tgt, hi_e, True)], True))
        self.features.add("partial-reset-slice")
        return name, t

    # ------------------------------------------- whole-design (wdo)

    def wdo_const_net(self, m, t):
        """A net driven by a constant (a tie-off); returns its name."""
        name = m.fresh("k")
        item = SAssign(m.fresh("a"), SRef(as_vec(t), name), self.const(t))
        self.add_sig(m, name, t, "comb", self.next_rank(), False, [])
        m.items.append(item)
        m.consts.append((name, t))
        self.features.add("wdo-const")
        return name

    def wdo_paramnet(self, m):
        """A net computed from a module parameter only: a constant inside
        one instance, different between instances."""
        w = self.wrng
        pt = SvT(32, True, True)
        e = SRef(pt, w.choice(m.params).name)
        for _ in range(w.range(1, 2)):
            c = SConst(pt, w.bits(8).rjust(32, "0"))
            op = w.choice(["+", "-", "*", "^"])
            e = SBin(bin_type(op, e.t, c.t), op, e, c)
        name = m.fresh("s")
        item = SAssign(m.fresh("a"), SRef(pt, name), e)
        self.add_sig(m, name, pt, "comb", self.next_rank(), False, [])
        m.items.append(item)
        self.features.add("wdo-param")

    def wdo_dead(self, m):
        """Logic whose results no live logic reads: no output port, no
        instance input, no observer.  Dead names stay out of the pool, so
        only other dead logic reads them."""
        w = self.wrng
        before = set(m.signals)
        self.deadmode = True
        try:
            k = w.weighted([("assign", 40), ("comb", 30), ("ff", 30)])
            if k == "assign":
                self.new_assign(m)
            elif k == "comb":
                self.new_comb(m, False)
            else:
                for clock, edge, regs, rk in self.plan_regs(m, w.range(1, 3)):
                    self.make_ff(m, clock, edge, regs, rk)
            if w.chance(50):
                self.new_assign(m)       # a second link of the dead chain
        finally:
            self.deadmode = False
        m.dead |= set(m.signals) - before
        self.features.add("wdo-dead")

    def wdo_child(self, m, depth):
        """A small module instantiated 2 to 4 times in m: the instances
        share one body, but differ in constant ports, parameters and in
        whether their outputs are read."""
        w = self.wrng
        pl = [(n, s) for n, s in m.signals.items()
              if s.kind not in ("clk", "gen", "mem") and isinstance(s.t, SvT)
              and n != "rst" and n not in m.dead]
        if not pl:
            return
        picks = w.sample(pl, w.range(1, min(3, len(pl))))
        ports = []          # (formal, type, same-typed actuals, constants)
        for j, (n, s) in enumerate(picks):
            same = [x for x, xs in pl if as_vec(xs.t) == as_vec(s.t)]
            consts = [self.wdo_const_net(m, s.t)
                      for _ in range(w.range(1, 2))]
            ports.append(("i%d" % j, s.t, same, consts))
        self.n_mod += 1
        name = "m%d" % self.n_mod
        # every actual is older than the module, so its rank is covered;
        # the port takes any value of the one clock domain
        facts = SSignal("i", SvT(1), False, None, "in", self.rank, False,
                        ["c0", "off"])
        self.shared += 1
        mod, cm = self.module(name, depth + 1,
                              [(pn, t, facts) for pn, t, _, _ in ports],
                              m.clocks, m.reset, w.range(1, 2))
        self.shared -= 1
        mparams = list(mod.params)
        # one constant per port shared by all instances, or varying
        fixed = [w.choice(c) for _, _, _, c in ports]
        for _ in range(w.range(2, 4)):
            label = m.fresh("u")
            pms = [SPMap(c, c) for c in m.clocks]
            if m.reset:
                pms.append(SPMap(m.reset[0], m.reset[0]))
            for j, (pn, t, same, consts) in enumerate(ports):
                r = w.below(100)
                act = fixed[j] if r < 35 else w.choice(consts) if r < 60 \
                    else w.choice(same)
                pms.append(SPMap(pn, act))
            outs = []
            for p in mod.ports:
                if p.dir != "out":
                    continue
                inner = cm.signals[p.name]
                an = m.fresh("s")
                self.add_sig(m, an, p.t, "inst", inner.rank, inner.quiet,
                             inner.times)
                if w.chance(35):
                    outs.append(an)          # nobody reads this output
                pms.append(SPMap(p.name, an))
            ov = [SLParam(lp.name, w.range(0, 9)) for lp in mparams
                  if w.chance(70)]
            m.items.append(SInst(label, name, pms, ov))
            m.dead |= set(outs)
        self.features.add("hier")
        self.features.add("wdo-shared")

    # ---------------------------------------------------------- modules

    def module(self, name, depth, inputs, clocks, reset, n_out):
        """inputs: [(port, type, SSignal facts of the actual)]."""
        rng = self.rng
        p = self.p
        m = _Mod(name, depth)
        m.clocks = list(clocks)
        m.reset = reset
        for c in clocks:
            if c in ("gclk", "cdiv") and depth == 0:
                continue
            m.ports.append(SPort(c, "in", SvT(1, False, False, True)))
            self.add_sig(m, c, SvT(1, False, False, True), "clk", 0, True,
                         [], port=True)
        if reset:
            m.ports.append(SPort(reset[0], "in", SvT(1, False, False, True)))
            self.add_sig(m, reset[0], SvT(1, False, False, True), "clk", 0,
                         True, ["off"], port=True)
        if self.wrng is not None:
            for j in range(self.wrng.range(1, 2)):
                m.params.append(SLParam("par%d" % j, self.wrng.range(0, 9)))
        for pn, t, f in inputs:
            m.ports.append(SPort(pn, "in", t))
            # a bit input port has no value change at time 0, but nvc-sv
            # wakes always @* readers of it (a known difference); not quiet,
            # so @* blocks do not read it
            q = f.quiet and not t.bit
            self.add_sig(m, pn, t, "in", f.rank, q, f.times, port=True)
        if depth == 0:
            self.top_clocks(m)
        groups = self.plan_regs(m, rng.range(*p["n_reg"]))
        if self.sw["ram"] or "rams" in p:
            for _ in range(rng.range(*p.get("rams", (1, 1)))):
                self.new_ram(m)
        n_comb = rng.range(*p["n_comb"])
        n_child = rng.range(*p["children"]) if depth < p["hier"] else 0
        steps = ["comb"] * n_comb + ["child"] * n_child
        if self.wrng is not None:
            w = self.wrng
            for _ in range(w.range(1, 3)):
                t = self.vtype()
                self.wdo_const_net(m, t)
            steps += ["dead"] * w.range(1, 3) + ["paramnet"] * w.range(1, 2)
        if self.sw["genfor"]:
            steps.append("genfor")
        if self.sw["genif"]:
            steps.append("genif")
        rng.shuffle(steps)
        for st in steps:
            if st == "child":
                if self.wrng is not None and self.wrng.chance(70):
                    self.wdo_child(m, depth)
                else:
                    self.child(m, depth)
            elif st == "dead":
                self.wdo_dead(m)
            elif st == "paramnet":
                self.wdo_paramnet(m)
            elif st == "genfor":
                self.new_genfor(m)
            elif st == "genif":
                self.new_genif(m)
            else:
                k = rng.weighted([("assign", 40), ("comb", 40)] +
                                 ([("star", 25)] if self.sw["star"] else []))
                if k == "assign":
                    self.new_assign(m)
                else:
                    self.new_comb(m, k == "star")
        if p.get("t0c"):
            self.t0_clocks(m)
        for clock, edge, regs, reset_k in groups:
            self.make_ff(m, clock, edge, regs, reset_k)
        # outputs: a register or a continuous assignment
        outs = []
        for _ in range(n_out):
            on = m.fresh("o")
            regs = [(n, s) for n, s in m.signals.items()
                    if s.kind == "reg" and isinstance(s.t, SvT)
                    and n not in m.dead
                    and n not in [o for o, _ in outs]]
            pl = self.pool(m)
            if regs and rng.chance(25):
                rn, rs = rng.choice(regs)
                t = rs.t
                e = SRef(t, rn)
            else:
                t = self.vtype()
                e = self.expr(m, pl, self.mems(m), p["depth"])
            item = SAssign(m.fresh("a"), SRef(t, on), e)
            rk, q, ts = self.facts(m, svir.item_rw(item)[0])
            m.ports.append(SPort(on, "out", t))
            self.add_sig(m, on, t, "comb", self.next_rank(), False, ts,
                         port=True)
            m.items.append(item)
            outs.append((on, t))
        if self.observe.monitors and not self.shared:
            cands = [n for n, s in m.signals.items()
                     if s.kind in ("reg", "comb", "star", "inst")]
            for n in rng.sample(cands, min(len(cands), rng.range(1, 6))):
                m.items.append(SMonitor(m.fresh("mon"), n))
        if self.srng is not None:
            self.add_assertions(m)
        if not self.deadmode:
            extra_regs = []
            if (depth > 0 and self.core_rng.chance(45)) \
                    or (depth == 0 and self.core_rng.chance(25)):
                extra_regs.append(self.new_const_init(m))
            if m.reset is not None and self.reset[2] in ("async", "mixed") \
                    and not self.clean and self.core_rng.chance(35):
                extra_regs.append(self.new_partial_reset_vec(m))
            # Fold into the last output assign so submodule regs stay live
            # without perturbing existing port lists or self.rng draws.
            if extra_regs and outs:
                for idx in range(len(m.items) - 1, -1, -1):
                    it = m.items[idx]
                    if isinstance(it, SAssign) and isinstance(it.target, SRef) \
                            and it.target.name == outs[-1][0]:
                        rhs = it.value
                        for rn, rt in extra_regs:
                            bt = svir.bin_type("^", svir.as_vec(rhs.t), rt)
                            rhs = SBin(bt, "^", rhs, SRef(rt, rn))
                        m.items[idx] = SAssign(it.label, it.target, rhs)
                        break
        mod = SModule(name, m.ports, m.typedefs, m.lparams,
                      [m.signals[n] for n in [x.name for x in m.ports]] +
                      [m.signals[n] for n in m.order], m.items, m.params)
        self.modules.append(mod)
        return mod, m

    # --------------------------------------- assertions and report procs

    def _sva_pick_sig(self, pl):
        """Pick a signal (name, type) from pl using self.srng, preferring
        plain vectors."""
        r = self.srng
        vecs = [(n, t) for n, t in pl if isinstance(t, SvT)]
        return r.choice(vecs if vecs and r.chance(85) else pl)

    def _sva_slice(self, n, t, max_w=4):
        """A 1..max_w bit expression from signal (n, t)."""
        r = self.srng
        vt = as_vec(t)
        ref = self.ref(n, t)
        if vt.w == 1:
            return ref
        if max_w == 1:
            if r.chance(55):
                return SBsel(SvT(1, False, vt.bit), ref,
                             idxc(r.range(0, vt.w - 1)))
            op = r.choice(["|", "&", "^"])
            return SUn(SvT(1, False, vt.bit), op, ref)
        if vt.w <= max_w and r.chance(60):
            return ref
        w = r.range(1, min(max_w, vt.w))
        if w == 1:
            return SBsel(SvT(1, False, vt.bit), ref,
                         idxc(r.range(0, vt.w - 1)))
        lo = r.range(0, vt.w - w)
        return SPsel(SvT(w, False, vt.bit), ref, lo + w - 1, lo)

    def _sva_const_bits(self, t):
        r = self.srng
        k = r.below(6)
        if k == 0:
            v = "0" * t.w
        elif k == 1:
            v = "1" * t.w
        else:
            v = r.bits(t.w)
        return SConst(SvT(t.w, False, t.bit), v)

    def _sva_atom(self, pl, allow_svafn=False):
        """A single boolean-ish predicate over pl (no memories)."""
        r = self.srng
        opts = [("bit", 35), ("cmp_const", 25), ("cmp_sig", 20),
                ("known", 15)]
        if allow_svafn:
            opts += [("edge", 25), ("past", 20)]
        k = r.weighted(opts)
        n, t = self._sva_pick_sig(pl)
        if k == "known":
            self.features.add("sva-isunknown")
            e = SSvaFn(SvT(1, False, True), "$isunknown", self.ref(n, t))
            return SUn(SvT(1, False, True), "!", e) if r.chance(80) else e
        if k == "edge":
            fn = r.choice(["$rose", "$fell", "$stable", "$changed"])
            self.features.add("sva-prop-" + fn[1:])
            arg = self._sva_slice(n, t, 1 if fn in ("$rose", "$fell") else 4)
            e = SSvaFn(SvT(1, False, True), fn, arg)
            return SUn(SvT(1, False, True), "!", e) if r.chance(25) else e
        if k == "past":
            ticks = 2 if r.chance(30) else 0
            self.features.add("sva-prop-past")
            arg = self._sva_slice(n, t, 4)
            pe = SSvaFn(arg.t, "$past", arg, ticks)
            if arg.t.w == 1 and r.chance(50):
                return SUn(SvT(1, False, pe.t.bit), "!", pe) \
                    if r.chance(30) else pe
            if r.chance(55):
                n2, t2 = self._sva_pick_sig(pl)
                rhs = self._sva_slice(n2, t2, arg.t.w)
                op = r.choice(["==", "!="])
                return SBin(bin_type(op, pe.t, rhs.t), op, pe, rhs)
            c = self._sva_const_bits(pe.t)
            op = r.choice(["==", "!="])
            return SBin(bin_type(op, pe.t, c.t), op, pe, c)
        if k == "bit":
            e = self._sva_slice(n, t, 1)
            return SUn(SvT(1, False, e.t.bit), "!", e) if r.chance(40) else e
        if k == "cmp_const":
            a = self._sva_slice(n, t, 4)
            c = self._sva_const_bits(a.t)
            op = r.choice(["==", "!=", "===", "!=="])
            return SBin(bin_type(op, a.t, c.t), op, a, c)
        # cmp_sig
        a = self._sva_slice(n, t, 4)
        n2, t2 = self._sva_pick_sig(pl)
        b = self._sva_slice(n2, t2, a.t.w)
        op = r.choice(["==", "!=", "<", ">="])
        return SBin(bin_type(op, a.t, b.t), op, a, b)

    def _sva_cond(self, pl, mode="freq", allow_svafn=False):
        """Condition tuned for frequency: 'freq' (often true), 'rare'
        (seldom true), or 'mostly_true' (for assertions that fail
        occasionally)."""
        r = self.srng
        if mode == "rare":
            if r.chance(55):
                a = self._sva_atom(pl, allow_svafn)
                b = self._sva_atom(pl, allow_svafn)
                c = SBin(bin_type("&&", a.t, b.t), "&&", a, b)
                if r.chance(40):
                    d = self._sva_atom(pl, allow_svafn)
                    c = SBin(bin_type("&&", c.t, d.t), "&&", c, d)
                return c
            n, t = self._sva_pick_sig(pl)
            a = self._sva_slice(n, t, 4)
            if a.t.w < 2:
                b = self._sva_atom(pl, allow_svafn)
                return SBin(bin_type("&&", a.t, b.t), "&&", a, b)
            c = self._sva_const_bits(a.t)
            return SBin(bin_type("==", a.t, c.t), "==", a, c)
        if mode == "mostly_true":
            if self.sva_quiet and r.chance(80):
                # tautology (always holds, exercises quiet/fast-exit path)
                n, t = self._sva_pick_sig(pl)
                a = self._sva_slice(n, t, 4)
                return SBin(bin_type("===", a.t, a.t), "===", a, a)
            if r.chance(50):
                # fail only when conjunction holds -> occasional failure
                bad = self._sva_cond(pl, "rare", allow_svafn)
                return SUn(SvT(1, False, bad.t.bit), "!", bad)
            a = self._sva_atom(pl, allow_svafn)
            if r.chance(60):
                b = self._sva_atom(pl, allow_svafn)
                return SBin(bin_type("||", a.t, b.t), "||", a, b)
            return a
        # freq
        a = self._sva_atom(pl, allow_svafn)
        if r.chance(40):
            b = self._sva_atom(pl, allow_svafn)
            op = r.choice(["||", "&&"])
            return SBin(bin_type(op, a.t, b.t), op, a, b)
        return a

    def _sva_rst_not_active(self, m):
        if m.reset is None:
            return None
        rn, lvl = m.reset
        ref = SRef(SvT(1, False, False, True), rn)
        return SUn(SvT(1, False, False), "!", ref) if lvl == "1" else ref

    def _sva_disable(self, m, pl):
        r = self.srng
        if m.reset is not None:
            rn, lvl = m.reset
            ref = SRef(SvT(1, False, False, True), rn)
            if r.chance(50):
                # OpenTitan style: rst !== 1'b0 (active-high) or !== 1'b1
                c = SConst(SvT(1), "0" if lvl == "1" else "1")
                return SBin(bin_type("!==", ref.t, c.t), "!==", ref, c)
            return ref if lvl == "1" else SUn(SvT(1, False, False), "!", ref)
        if pl and r.chance(35):
            n, t = self._sva_pick_sig(pl)
            return self._sva_slice(n, t, 1)
        return None

    def _sva_pick_clock(self, m):
        r = self.srng
        clock = "clk" if r.chance(75) else r.choice(m.clocks)
        pl = self.pool(m, nodv=(clock == "cdiv"))
        if not pl:
            clock = "clk"
            pl = self.pool(m)
        edge = "neg" if clock in ("clk", "clk2") and r.chance(25) else "pos"
        return clock, edge, pl

    def _sva_disp(self, m, pl, tag, kind=None):
        r = self.srng
        if kind is None:
            kind = r.weighted([("display", 55), ("error", 35),
                               ("warning", 10)])
        args = []
        if pl and r.chance(60):
            n, t = self._sva_pick_sig(pl)
            args.append(self._sva_slice(n, t, 8))
        return SDisplay(kind, tag, args)

    def _add_report_proc(self, m):
        """Clocked report process with no state assignments (R-cone target):
        frequent hits, rare hits, constant-false guards, $display/$error."""
        r = self.srng
        clock, edge, pl = self._sva_pick_clock(m)
        if not pl:
            return
        label = m.fresh("rp")
        body = []
        # optional constant-false guard (dead report elimination target)
        if r.chance(60):
            if r.chance(50):
                lp = SLParam(m.fresh("lpv"), 0)
                m.lparams.append(lp)
                lref = SRef(SvT(32, True, True), lp.name)
                z = SConst(SvT(32, True, True), "0" * 32)
                cfalse = SBin(bin_type("!=", lref.t, z.t), "!=", lref, z)
            else:
                cfalse = SConst(SvT(1, False, True), "0")
            body.append(SIf(cfalse, [self._sva_disp(m, pl, label + "_dead",
                                                    "display")], None))
            self.features.add("sva-const-false")
        # 1-2 guarded report statements (mix of rare, frequent, case)
        for j in range(r.range(1, 2)):
            tag = "%s_%d" % (label, j)
            shape = r.weighted([("rare", 40), ("freq", 40), ("case", 20)])
            if shape == "case":
                n, t = self._sva_pick_sig(pl)
                sel = self._sva_slice(n, t, 2)
                w = sel.t.w
                labs_used = set()
                items = []
                for k in range(r.range(1, min(2, 1 << w))):
                    lb = r.bits(w)
                    if lb not in labs_used:
                        labs_used.add(lb)
                        items.append(SItem([lb], [self._sva_disp(
                            m, pl, "%s_c%d" % (tag, k))]))
                if items:
                    body.append(SCase("case", "", sel, items, None))
                    self.features.add("sva-report-case")
            else:
                cond = self._sva_cond(pl, "rare" if self.sva_quiet else shape,
                                      False)
                kind = "display" if self.sva_quiet else r.weighted(
                    [("display", 55), ("error", 35), ("warning", 10)])
                disp = self._sva_disp(m, pl, tag, kind)
                body.append(SIf(cond, [disp], None))
                self.features.add("sva-report-" + shape)
                self.features.add("sva-report-" + kind)
        rst_ok = self._sva_rst_not_active(m)
        if rst_ok is not None and r.chance(65):
            body = [SIf(rst_ok, body, None)]
        plain = r.chance(30)
        m.items.append(SFF(label, clock, edge, None, [], body, plain))
        self.features.add("sva-report")

    def _add_imm_assert_ff(self, m):
        """Clocked simple immediate assertion (BlackParrot style R-cone)."""
        r = self.srng
        clock, edge, pl = self._sva_pick_clock(m)
        if not pl:
            return
        label = m.fresh("ia")
        cond = self._sva_cond(pl, "mostly_true", False)
        if r.chance(15):
            fail_body = None        # default assertion violation message
        else:
            kind = r.weighted([("error", 75), ("warning", 15),
                               ("display", 10)])
            fail_body = [self._sva_disp(m, pl, label + "_fail", kind)]
        stmt = SImmAssert(cond, None, fail_body)
        rst_ok = self._sva_rst_not_active(m)
        body = [SIf(rst_ok, [stmt], None)] if (rst_ok is not None
                                               and r.chance(75)) else [stmt]
        plain = r.chance(25)
        m.items.append(SFF(label, clock, edge, None, [], body, plain))
        self.features.add("sva-imm-ff")

    def _add_imm_assert_comb(self, m):
        """Combinational simple immediate assertion (always_comb).
        Reads a single register (or input) so updates are atomic and free of
        reconvergent combinational glitches across engines."""
        r = self.srng
        cands = [(n, s) for n, s in m.signals.items()
                 if s.kind == "reg" and isinstance(s.t, SvT)
                 and n not in m.dead]
        if not cands:
            cands = [(n, s) for n, s in m.signals.items()
                     if s.kind == "in" and isinstance(s.t, SvT)
                     and n != "rst" and n not in m.dead]
        if not cands:
            return
        n, s = r.choice(cands)
        pl = [(n, s.t)]
        label = m.fresh("ic")
        cond = self._sva_cond(pl, "mostly_true", False)
        if r.chance(15):
            fail_body = None
        else:
            fail_body = [self._sva_disp(m, pl, label + "_fail",
                                        "error" if r.chance(85)
                                        else "warning")]
        stmt = SImmAssert(cond, None, fail_body)
        # Only guard with rst when the signal does not also change at 'off'
        # (async reset), so rst and signal never race in the same time step
        rst_ok = self._sva_rst_not_active(m)
        if rst_ok is not None and "off" not in s.times and r.chance(60):
            body = [SIf(rst_ok, [stmt], None)]
        else:
            body = [stmt]
        m.items.append(SComb(label, False, [], body))
        self.features.add("sva-imm-comb")

    def _add_concurrent_assert(self, m):
        """Module-level concurrent assertion (C-cone target): boolean
        invariants, |->, |=>, $past, $rose/$fell/$stable/$changed,
        disable iff, and occasional ##1 sequences."""
        r = self.srng
        clock, edge, pl = self._sva_pick_clock(m)
        if not pl:
            return
        label = m.fresh("ap")
        dis = self._sva_disable(m, pl) if r.chance(80) else None
        if dis is not None:
            self.features.add("sva-disable")
        shape = r.weighted([
            ("inv", 22),
            ("ov", 26),
            ("nov", 24),
            ("svafn", 18),
            ("seq", 10),
        ])
        ante = mid = None
        if shape == "inv":
            op = ""
            conseq = self._sva_cond(pl, "mostly_true", allow_svafn=True)
            self.features.add("sva-prop-inv")
        elif shape == "ov":
            op = "|->"
            ante = self._sva_cond(pl, "rare" if r.chance(40) else "freq",
                                  allow_svafn=True)
            conseq = self._sva_cond(pl, "mostly_true", allow_svafn=True)
            self.features.add("sva-prop-ov")
        elif shape == "nov":
            op = "|=>"
            ante = self._sva_cond(pl, "rare" if r.chance(40) else "freq",
                                  allow_svafn=True)
            conseq = self._sva_cond(pl, "mostly_true", allow_svafn=True)
            self.features.add("sva-prop-nov")
        elif shape == "svafn":
            op = r.choice(["|->", "|=>", ""])
            fn = r.choice(["$past", "$rose", "$fell", "$stable", "$changed"])
            n, t = self._sva_pick_sig(pl)
            if fn == "$past":
                ticks = 2 if r.chance(30) else 0
                arg = self._sva_slice(n, t, 4)
                pe = SSvaFn(arg.t, "$past", arg, ticks)
                n2, t2 = self._sva_pick_sig(pl)
                rhs = self._sva_slice(n2, t2, arg.t.w)
                op_c = r.choice(["==", "!="])
                fn_expr = SBin(bin_type(op_c, pe.t, rhs.t), op_c, pe, rhs)
                self.features.add("sva-prop-past")
            else:
                arg = self._sva_slice(
                    n, t, 1 if fn in ("$rose", "$fell") else 4)
                fn_expr = SSvaFn(SvT(1, False, True), fn, arg)
                self.features.add("sva-prop-" + fn[1:])
            if op == "":
                conseq = SUn(SvT(1, False, fn_expr.t.bit), "!", fn_expr) \
                    if r.chance(50) else fn_expr
                self.features.add("sva-prop-inv")
            else:
                if r.chance(50):
                    ante = fn_expr
                    conseq = self._sva_cond(pl, "mostly_true",
                                            allow_svafn=True)
                else:
                    ante = self._sva_cond(pl, "freq", allow_svafn=False)
                    conseq = fn_expr
                self.features.add("sva-prop-ov" if op == "|->"
                                  else "sva-prop-nov")
        else:
            op = r.choice(["##1|->", "|->##1"])
            ante = self._sva_cond(pl, "freq", allow_svafn=False)
            if op == "##1|->":
                mid = self._sva_cond(pl, "freq", allow_svafn=False)
            conseq = self._sva_cond(pl, "mostly_true", allow_svafn=False)
            self.features.add("sva-prop-seq")
        if r.chance(15):
            fail_body = None
        else:
            args = []
            if r.chance(25):
                n, t = self._sva_pick_sig(pl)
                args.append(self._sva_slice(n, t, 8))
            fail_body = [SDisplay("error", label + "_fail", args)]
        m.items.append(SAssertProp(label, clock, edge, dis, op, ante, conseq,
                                   mid, None, fail_body, "assert"))
        self.features.add("sva-prop")

    def add_assertions(self, m):
        """Append clocked report processes, immediate assertions (FF and comb)
        and concurrent assertions to module m (driven by self.srng)."""
        r = self.srng
        for _ in range(r.range(1, 2)):
            self._add_report_proc(m)
        for _ in range(r.range(1, 2)):
            self._add_imm_assert_ff(m)
        if r.chance(80):
            self._add_imm_assert_comb(m)
        for _ in range(r.range(2, 4)):
            self._add_concurrent_assert(m)
        self.features.add("sva")

    def t0_clocks(self, m):
        """Clock nets driven by an always_comb block with a constant: the
        only event is the change from x at time zero.  Counters clocked by
        them (on either edge) count that event, so an engine that misses
        it, or sees it for the wrong edge, shows in the output.  The
        counters read only themselves and the nets are not clocks of any
        other process, so the designs stay race free."""
        rng = self.rng.fork("t0c")
        t1 = SvT(1, False, False, True)
        for _ in range(rng.range(1, 2)):
            clk = m.fresh("tk")
            val = rng.choice(["0", "1"])
            self.add_sig(m, clk, t1, "gen", 0, False, [])
            m.items.append(SComb(m.fresh("t"), False, [],
                                 [SAsg(SRef(t1, clk), SConst(t1, val))]))
            # x -> 1 is a rising edge only, x -> 0 a falling edge only
            for edge in rng.sample(["pos", "neg"], rng.range(1, 2)):
                w = rng.choice([1, 4, 8])
                t = SvT(w)
                n = m.fresh("tc")
                # a reset (clean cases need one) clears the counter at
                # 3 ns when it is asynchronous: the count then shows only
                # in the monitors, and a synchronous one never fires
                rk = None
                if m.reset and (self.clean or rng.chance(40)):
                    rk = rng.choice(["sync", "async"])
                times = ["c0"] + (["off"] if rk == "async" else [])
                self.add_sig(m, n, t, "reg", 0, False, times,
                             init="0" * w)
                rst = None
                if rk:
                    rst = SReset(m.reset[0], m.reset[1], rk == "async",
                                 [SAsg(SRef(t, n), SConst(t, "0" * w), True)])
                one = "0" * (w - 1) + "1"
                m.items.append(SFF(m.fresh("p"), clk, edge, rst, [],
                                   [SAsg(SRef(t, n),
                                         SBin(t, "+", SRef(t, n),
                                              SConst(t, one)), True)],
                                   rng.chance(30)))
                on = m.fresh("o")
                item = SAssign(m.fresh("a"), SRef(t, on), SRef(t, n))
                m.ports.append(SPort(on, "out", t))
                self.add_sig(m, on, t, "comb", self.next_rank(), False,
                             times, port=True)
                m.items.append(item)
            if self.observe.monitors and not self.shared:
                m.items.append(SMonitor(m.fresh("mon"), clk))
        self.features.add("t0clk")

    def top_clocks(self, m):
        """Gated and divided clocks of the top module (from clk2)."""
        if self.clkv:
            t1 = SvT(1, False, False, True)
            t4 = SvT(4, False, False, False)
            self.add_sig(m, "clkv", t4, "gen", 0, True, [])
            c_ref = SRef(t1, "clk")
            nc_ref = SUn(t1, "~", c_ref)
            m.items.append(SAssign("aclkv", SRef(t4, "clkv"),
                                   SCat(t4, [nc_ref, c_ref, nc_ref, c_ref])))
        if self.gclk:
            reset_k = self.reset_kind(m, "clk2") if m.reset else None
            self.add_sig(m, "gen_l", SvT(1, False, False, True), "reg", 0,
                         True, self.domain_times("clk2", "neg", reset_k))
            pl = [(n, s.t) for n, s in m.signals.items() if s.kind == "in"]
            e = self.expr(m, pl, [], 1) if pl else self.const(SvT(1))
            e1 = SUn(SvT(1, False, e.t.bit), "|", e)
            rst = None
            if reset_k:
                rst = SReset(m.reset[0], m.reset[1], reset_k == "async",
                             [SAsg(SRef(SvT(1, False, False, True), "gen_l"),
                                   SConst(SvT(1), "1"), True)])
            m.items.append(SFF("pgen", "clk2", "neg", rst, [],
                               [SAsg(SRef(SvT(1, False, False, True),
                                          "gen_l"), e1, True)]))
            self.add_sig(m, "gclk", SvT(1, False, False, True), "gen", 0,
                         True, [])
            m.items.append(SAssign("agclk", SRef(SvT(1, False, False, True),
                                                 "gclk"),
                                   SBin(SvT(1), "&",
                                        SRef(SvT(1, False, False, True),
                                             "clk2"),
                                        SRef(SvT(1, False, False, True),
                                             "gen_l"))))
            m.clocks.append("gclk")
            self.features.add("gclk")
        if self.cdiv:
            self.add_sig(m, "cdiv", SvT(1, False, False, True), "gen", 0,
                         True, [], init="0")
            m.items.append(SFF("pcdiv", "clk2", "pos", None, [],
                               [SAsg(SRef(SvT(1, False, False, True), "cdiv"),
                                     SUn(SvT(1, False, False, True), "~",
                                         SRef(SvT(1, False, False, True),
                                              "cdiv")), True)], True))
            m.clocks.append("cdiv")
            self.features.add("cdiv")

    def child(self, m, depth):
        rng = self.rng
        self.n_mod += 1
        name = "m%d" % self.n_mod
        pl = [(n, s) for n, s in m.signals.items()
              if s.kind not in ("clk", "gen", "mem") and isinstance(s.t, SvT)
              and n != "rst" and n not in m.dead]
        if not pl:
            return
        k = rng.range(1, min(4, len(pl)))
        picks = rng.sample(pl, k)
        inputs = [("i%d" % j, s.t, s) for j, (n, s) in enumerate(picks)]
        mod, cm = self.module(name, depth + 1, inputs, m.clocks, m.reset,
                              rng.range(1, 3))
        label = m.fresh("u")
        pms = [SPMap(c, c) for c in m.clocks]
        if m.reset:
            pms.append(SPMap(m.reset[0], m.reset[0]))
        pms += [SPMap("i%d" % j, n) for j, (n, s) in enumerate(picks)]
        for p in mod.ports:
            if p.dir != "out":
                continue
            inner = cm.signals[p.name]
            an = m.fresh("s")
            self.add_sig(m, an, p.t, "inst", inner.rank, inner.quiet,
                         inner.times)
            pms.append(SPMap(p.name, an))
        m.items.append(SInst(label, name, pms))
        self.features.add("hier")

    # --------------------------------------------------------- testbench

    def top_inputs(self):
        rng = self.rng.fork("inputs")
        modes = rng.sample(["fall", "rise", "offset"], rng.range(1, 3))
        ins = []
        for j in range(rng.range(*self.p["n_in"])):
            t = self.vtype()
            mode = rng.choice(modes)
            off = rng.choice(svir.OFFSETS) if mode == "offset" else 0
            times = ["off"] + (["c0"] if mode != "offset" else [])
            # the testbench drives a 4-state variable: see the bit-port
            # note in module()
            f = SSignal("i%d" % j, t, False, None, "in", 0, not t.bit, times)
            ins.append(("i%d" % j, t, f, mode, off))
        return ins

    def gen_tb(self, top, ins):
        rng = self.rng.fork("tb")
        cycles = rng.range(20, 60)
        clocks = [SClock("clk", PERIOD // 2, PERIOD // 2)]
        if self.clk2:
            half = rng.choice([10, 20, 30])
            clocks.append(SClock("clk2", half, rng.choice([5, 15, 25])))
        reset = None
        clean_from = 0
        if self.reset:
            r = rng.range(1, 3)
            level = self.reset[1]
            rel_ns = 3 + r * PERIOD
            xz_ns, xz_val, xz_end_ns, xz_end_val, xz_rel_ns = 0, "", 0, "", 0
            if not self.clean and self.reset[2] in ("async", "mixed") \
                    and cycles >= 6 and self.core_rng.chance(35):
                cr = self.core_rng
                inact = "0" if level == "1" else "1"
                cand_xz = rel_ns + PERIOD
                cand_end = cand_xz + 4
                cand_rel = cand_xz + PERIOD
                if cand_rel < cycles * PERIOD:
                    xz_ns = cand_xz
                    xz_val = cr.choice(["x", "z"])
                    xz_end_ns = cand_end
                    if cr.chance(50):
                        xz_end_val = inact
                    else:
                        xz_end_val = level
                        xz_rel_ns = cand_rel
                    self.features.add("arst-xz-edge")
            reset = STbReset("rst", level, 3, rel_ns, xz_ns, xz_val,
                             xz_end_ns, xz_end_val, xz_rel_ns)
            clean_from = r + 1
        inputs = []
        for name, t, f, mode, off in ins:
            vals = []
            hold = rng.choice([0, 20, 50, 80])
            for c in range(cycles):
                if vals and rng.chance(hold):
                    vals.append(vals[-1])
                    continue
                v = self.const(t, xz=False).value
                if c > 0 and not self.clean and rng.chance(self.p["xz"] // 4):
                    v = "".join(ch if rng.chance(70) else rng.choice("xz")
                                for ch in v)
                    self.features.add("xz-input")
                vals.append(v)
            inputs.append(SInput(name, mode, off, vals))
            self.features.add("in-" + mode)
        dump = []
        return STb(PERIOD, cycles, clocks, reset, inputs, self.observe, dump,
                   clean_from)

    def tree(self):
        """([(scope, module)] of every instance below the top module, top
        first, scope "" for it and "u0.u1" below; instances of one module
        have one entry each)."""
        mods = {m.name: m for m in self.modules}
        out = []

        def walk(scope, m):
            out.append((scope, m))
            for it in m.items:
                if isinstance(it, SInst):
                    walk(scope + "." + it.label if scope else it.label,
                         mods[it.module])
        walk("", mods["m0"])
        return out

    def reduced_tb(self, tb):
        """Reduced visibility: the final dump names a few nets anywhere in
        the hierarchy (live or dead, in shared bodies), the access file lists
        random scopes and nets.  Both come from their own streams."""
        rng = self.rng.fork("reduced")
        inst = self.tree()
        nets = []
        for scope, m in inst:
            for sg in m.signals:
                if sg.kind in ("reg", "comb", "star", "inst", "in") and \
                   isinstance(sg.t, (SvT, SvStruct)) and sg.name != "rst":
                    nets.append(("%s.%s" % (scope, sg.name)) if scope
                                else sg.name)
        if self.observers == "reduced" and nets:
            tb.dump = sorted(rng.sample(nets, rng.range(1, min(6,
                                                               len(nets)))))
        specs = []
        if self.observers != "full" and rng.chance(65):
            scopes = [sc for sc, _ in inst]
            for _ in range(rng.range(1, 4)):
                sc = rng.choice(scopes)
                base = "fz_tb.dut" + ("." + sc if sc else "")
                k = rng.weighted([("star", 40), ("deep", 15), ("net", 35),
                                  ("pat", 10)])
                mods = [m for s2, m in inst if s2 == sc]
                names = [sg.name for sg in mods[0].signals]
                if k == "star":
                    g = base + ".*"
                elif k == "deep":
                    g = base + ".**"
                elif k == "net" and names:
                    g = base + "." + rng.choice(names)
                else:
                    g = base + "." + rng.choice("sro") + "*"
                pre = rng.weighted([("r:", 40), ("rw:", 30), ("", 20),
                                    ("-", 10)])
                specs.append(pre + g)
        tb.access = specs

    def generate(self):
        ins = self.top_inputs()
        clocks = ["clk"] + (["clk2"] if self.clk2 else [])
        reset = (self.reset[0], self.reset[1]) if self.reset else None
        top, tm = self.module("m0", 0, [(n, t, f) for n, t, f, _, _ in ins],
                              clocks, reset, self.rng.range(*self.p["n_out"]))
        tb = self.gen_tb(top, ins)
        if self.observers == "full":
            tb.dump = [n for n in tm.order
                       if tm.signals[n].kind in ("reg", "comb", "star")
                       and not isinstance(tm.signals[n].t, SvMem)][:12]
        if self.observers == "reduced" or self.wrng is not None:
            self.reduced_tb(tb)
        feats = sorted(self.features | {"obs:" + self.observers} |
                       ({"clean"} if self.clean else set()))
        return SvCase(1,
                      self.seed, self.tier, self.profile, feats, self.clean,
                      SDesign("m0", self.modules), tb)


def generate(seed, profile=None, observers=None, obs_weights=None, sva=False,
             tier="S1"):
    return SvGen(seed, profile, observers, obs_weights, sva=sva,
                 tier=tier).generate()
