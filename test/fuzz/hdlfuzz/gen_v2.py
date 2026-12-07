"""Tier V2 generator: VHDL-2008 RTL shapes targeting VHDL islands round 1.

Covers (in addition to V1 constructs):
- constant concurrent assignments to whole signals, single bits, slices and
  record fields (with initial values equal and different from the constant);
- FF processes written as `wait until rising_edge(clk)` first, `wait until`
  last (runs once at time 0), and `wait on` lists;
- true multi-wait processes (`MultiWait`);
- resolved signals with a second tristate ('Z') driver, and a rejected
  (multi-wait) process driving another slice of a vector signal;
- comb-only leaf entities (1-2 processes) chained between registered
  instances, 3-5 levels of hierarchy, generate loops (`GenFor`), port maps
  with slices, constants and `open`;
- in-module monitors on internal signals of every hierarchy level;
- profile `many` for the olo shape (20-40 tiny instances).
"""

from . import ir
from .ir import (TLogic, TBits, TBool, TInt, TRecord, Field, Ref, Const,
                 Index, Slice, FieldRef, Concat, Unop, Binop, Shift, Resize,
                 Conv, Assign, If, Arm, Case, Alt, Port, Signal, CAssign,
                 CCond, CArm, CSel, CAlt, Comb, FF, MultiWait, Reset, Inst,
                 PortMap, GenFor, Monitor, Module, Design, FuzzCase)
from .prng import Rng
from . import gen as gen_v1
from . import tb as tbgen


V2_PROFILES = {
    "default": dict(n_in=(2, 4), n_out=(2, 3), n_reg=(2, 4), n_comb=(2, 5),
                    depth=2, wide=6, children=(1, 2), hier_depth=3,
                    proc=35, reset=65, init=60, cycles=(16, 36)),
    "const_mix": dict(n_in=(2, 3), n_out=(2, 3), n_reg=(2, 4), n_comb=(2, 4),
                      depth=2, wide=5, children=(1, 2), hier_depth=3,
                      proc=35, reset=60, init=70, cycles=(16, 32)),
    "wait_mix": dict(n_in=(2, 3), n_out=(2, 3), n_reg=(3, 6), n_comb=(1, 3),
                     depth=2, wide=5, children=(1, 2), hier_depth=3,
                     proc=30, reset=50, init=60, cycles=(16, 36)),
    "hier_deep": dict(n_in=(2, 3), n_out=(2, 3), n_reg=(1, 3), n_comb=(1, 3),
                      depth=2, wide=4, children=(1, 2), hier_depth=4,
                      proc=35, reset=60, init=55, cycles=(14, 28)),
    "resolved": dict(n_in=(2, 4), n_out=(2, 3), n_reg=(2, 4), n_comb=(2, 4),
                     depth=2, wide=5, children=(1, 2), hier_depth=3,
                     proc=35, reset=60, init=60, cycles=(16, 32)),
    "many": dict(n_in=(2, 4), n_out=(2, 3), n_reg=(1, 2), n_comb=(1, 2),
                 depth=2, wide=0, children=(0, 0), hier_depth=2,
                 proc=30, reset=60, init=60, cycles=(12, 24)),
}

V2_PROFILE_WEIGHTS = [
    ("default", 30),
    ("const_mix", 15),
    ("wait_mix", 15),
    ("hier_deep", 15),
    ("resolved", 10),
    ("many", 15),
]


class V2Generator(gen_v1.Generator):
    """V2 generator subclassing V1 helpers without altering V1 seeds."""

    def __init__(self, seed, profile=None):
        self.seed = seed
        self.tier = "V2"
        self.rng = Rng(seed)
        top = self.rng.fork("profile")
        self.profile = profile or top.weighted(V2_PROFILE_WEIGHTS)
        if self.profile not in V2_PROFILES:
            raise ValueError("unknown V2 profile %r" % self.profile)
        self.p = V2_PROFILES[self.profile]
        self.modules = []
        self.n_mod = 0
        sw = self.rng.fork("swarm")
        self.sw = {
            "ccond": sw.chance(65), "csel": sw.chance(50),
            "case": sw.chance(55), "mul": sw.chance(35),
            "concat": sw.chance(70), "slice": sw.chance(80),
            "conv": sw.chance(70), "shift": sw.chance(50),
            "reduce": sw.chance(50), "fall_edge": sw.chance(15),
            "explicit_sens": sw.chance(35), "partial_target": sw.chance(45),
            "signed": sw.chance(70), "slv": sw.chance(80),
            # V2-specific feature switches
            "const_whole": sw.chance(85 if self.profile == "const_mix" else 65),
            "const_bit": sw.chance(85 if self.profile == "const_mix" else 60),
            "const_slice": sw.chance(85 if self.profile == "const_mix" else 60),
            "const_rec": sw.chance(85 if self.profile == "const_mix" else 55),
            "wait_ff": sw.chance(95 if self.profile == "wait_mix" else 75),
            "multi_wait": sw.chance(90 if self.profile == "wait_mix" else 55),
            "tristate": sw.chance(95 if self.profile == "resolved" else 55),
            "reject_slice": sw.chance(90 if self.profile in ("resolved", "const_mix") else 55),
            "genfor": sw.chance(85 if self.profile in ("hier_deep", "many") else 65),
            "comb_chain": sw.chance(95 if self.profile in ("hier_deep", "many") else 75),
            "port_slice": sw.chance(75),
            "port_const": sw.chance(70),
            "port_open": sw.chance(70),
        }
        self.reset = None
        if sw.chance(self.p["reset"]):
            self.reset = ("rst", sw.choice(["1", "1", "0"]))
        obs = self.rng.fork("observe")
        self.observe = ir.Observe(vcd=obs.chance(80), monitors=obs.chance(95),
                                  sampler=True, final=True)
        self._comb_leaf_cache = {}
        self._tiny_reg_cache = {}

    def _w(self, rng):
        # Keep widths compact in V2 so 3-5 levels and `many` stay fast
        lo, hi = rng.weighted([((2, 8), 55), ((9, 16), 30), ((17, 32), 15)])
        return rng.range(lo, hi)

    def _diff_const_value(self, t, val):
        """Return a constant value of type t guaranteed different from val."""
        if isinstance(t, TLogic):
            return "1" if val == "0" else "0"
        assert isinstance(t, TBits)
        b0 = "1" if val[0] == "0" else "0"
        return b0 + val[1:]

    # ---------------------------------------------- comb-only leaf entity
    def make_comb_leaf(self, in_types, n_out=2, out_type=None):
        """Build a small comb-only leaf entity (no clk, 1-2 processes)."""
        rng = self.rng
        self.n_mod += 1
        name = "cl%d" % self.n_mod
        M = gen_v1._Mod(name)
        m = M.m
        for t in in_types:
            pn = M.fresh("i")
            m.ports.append(Port(pn, "in", t))
            M.avail.append((pn, t))
        # 1 or 2 internal comb items
        n_int = rng.range(1, 2)
        for _ in range(n_int):
            t = rng.choice(in_types) if rng.chance(70) else self.rtype()
            sn = self.new_signal(M, t)
            avail = list(M.avail)
            if rng.chance(45):
                body = [Assign(Ref(t, sn), self.expr(t, avail, 2))]
                if rng.chance(50):
                    body.append(If([Arm(self.cond(avail, 1),
                                        [Assign(Ref(t, sn), self.expr(t, avail, 2))])]))
                sens = None
                if self.sw["explicit_sens"] and rng.chance(40):
                    reads, _ = ir.stmts_rw(body)
                    sens = reads if reads else None
                m.items.append(Comb(M.fresh("p"), sens, [], body))
            else:
                m.items.append(CAssign(M.fresh("a"), Ref(t, sn),
                                       self.driver_expr(t, avail, 2)))
            M.combs.append((sn, t))
            M.avail.append((sn, t))
        # 1..n_out output ports (second output can be left `open` by callers)
        for k in range(n_out):
            if k == 0 and out_type is not None:
                t = out_type
            elif k == 0:
                t = M.combs[-1][1]
            else:
                t = M.combs[0][1] if len(M.combs) > 1 else in_types[0]
            on = M.fresh("o")
            m.ports.append(Port(on, "out", t))
            m.items.append(CAssign(M.fresh("a"), Ref(t, on),
                                   self.driver_expr(t, list(M.avail), 2)))
        if self.observe.monitors and M.combs:
            sn, _ = rng.choice(M.combs)
            m.items.append(Monitor(M.fresh("mon"), sn))
        self.modules.append(m)
        return m

    def make_tiny_reg(self, t):
        """Build a tiny 1-register entity for `many` / chained hierarchies."""
        rng = self.rng
        self.n_mod += 1
        name = "tr%d" % self.n_mod
        M = gen_v1._Mod(name)
        m = M.m
        m.ports.append(Port("clk", "in", TLogic()))
        if self.reset:
            m.ports.append(Port(self.reset[0], "in", TLogic()))
        m.ports.append(Port("i0", "in", t))
        M.avail.append(("i0", t))
        init = self.const_value(t) if rng.chance(60) else None
        rn = self.new_signal(M, t, init)
        M.regs.append((rn, t))
        M.avail.append((rn, t))
        # One tiny comb mix + one FF
        cn = self.new_signal(M, t)
        m.items.append(CAssign(M.fresh("a"), Ref(t, cn),
                               self.driver_expr(t, list(M.avail), 1)))
        M.combs.append((cn, t))
        M.avail.append((cn, t))
        style = self._pick_ff_style()
        r = None
        if self.reset:
            r = Reset(self.reset[0], self.reset[1], "sync",
                      [Assign(Ref(t, rn), self.const(t))])
        m.items.append(FF(M.fresh("p"), "clk", "rise", r, [],
                          [Assign(Ref(t, rn), Ref(t, cn))], style=style))
        m.ports.append(Port("o0", "out", t))
        m.items.append(CAssign(M.fresh("a"), Ref(t, "o0"), Ref(t, rn)))
        if self.observe.monitors:
            m.items.append(Monitor(M.fresh("mon"), rn))
        self.modules.append(m)
        return m

    def _pick_ff_style(self):
        if not self.sw["wait_ff"]:
            return "sens"
        return self.rng.weighted([
            ("sens", 30),
            ("wait_first", 30),
            ("wait_last", 20),
            ("wait_on", 20),
        ])

    # ---------------------------------------------- V2 special patterns
    def add_const_whole(self, M):
        """Constant concurrent assignment to a whole signal (init eq & ne)."""
        rng = self.rng
        for eq_init in (True, False):
            t = self.rtype()
            val = self.const_value(t)
            if eq_init:
                init = val
            else:
                init = None if rng.chance(30) else self._diff_const_value(t, val)
            sn = self.new_signal(M, t, init)
            M.m.items.append(CAssign(M.fresh("ca"), Ref(t, sn), Const(t, val)))
            M.combs.append((sn, t))
            M.avail.append((sn, t))

    def add_const_bit(self, M):
        """Constant concurrent assignment to a single bit + dynamic co-driver."""
        rng = self.rng
        w = rng.range(4, 12)
        t = TBits(w, signed=False, slv=rng.chance(50))
        bit_idx = rng.choice([0, w - 1, w // 2])
        bit_val = rng.choice("01")
        init_val = self.const_value(t)
        # Force init bit to match or differ from bit_val
        # Note: MSB is index 0 in string, bit (w-1) in VHDL downto
        pos = (w - 1) - bit_idx
        want_eq = rng.chance(50)
        init_bit = bit_val if want_eq else ("1" if bit_val == "0" else "0")
        init_str = init_val[:pos] + init_bit + init_val[pos + 1:]
        init = init_str if rng.chance(80) else None
        sn = self.new_signal(M, t, init)
        avail = list(M.avail)
        M.m.items.append(CAssign(M.fresh("cb"),
                                 Index(TLogic(), Ref(t, sn), bit_idx),
                                 Const(TLogic(), bit_val)))
        # Drive remaining slices dynamically
        if bit_idx > 0:
            lt = TBits(bit_idx, t.signed, t.slv)
            M.m.items.append(CAssign(M.fresh("a"),
                                     Slice(lt, Ref(t, sn), bit_idx - 1, 0),
                                     self.driver_expr(lt, avail, 2)))
        if bit_idx < w - 1:
            ht = TBits(w - 1 - bit_idx, t.signed, t.slv)
            M.m.items.append(CAssign(M.fresh("a"),
                                     Slice(ht, Ref(t, sn), w - 1, bit_idx + 1),
                                     self.driver_expr(ht, avail, 2)))
        M.combs.append((sn, t))
        M.avail.append((sn, t))

    def add_const_slice(self, M):
        """Constant concurrent assignment to a slice + dynamic co-driver."""
        rng = self.rng
        w = rng.range(6, 16)
        t = TBits(w, signed=False, slv=rng.chance(50))
        mid = rng.range(2, w - 2)
        hi_const = rng.chance(50)
        c_w = (w - mid) if hi_const else mid
        c_t = TBits(c_w, t.signed, t.slv)
        d_w = w - c_w
        d_t = TBits(d_w, t.signed, t.slv)
        c_val = self.const_value(c_t)
        d_init = self.const_value(d_t)
        c_init = c_val if rng.chance(50) else self._diff_const_value(c_t, c_val)
        init = (c_init + d_init) if hi_const else (d_init + c_init)
        if rng.chance(20):
            init = None
        sn = self.new_signal(M, t, init)
        avail = list(M.avail)
        if hi_const:
            M.m.items.append(CAssign(M.fresh("cs"),
                                     Slice(c_t, Ref(t, sn), w - 1, mid),
                                     Const(c_t, c_val)))
            M.m.items.append(CAssign(M.fresh("a"),
                                     Slice(d_t, Ref(t, sn), mid - 1, 0),
                                     self.driver_expr(d_t, avail, 2)))
        else:
            M.m.items.append(CAssign(M.fresh("cs"),
                                     Slice(c_t, Ref(t, sn), mid - 1, 0),
                                     Const(c_t, c_val)))
            M.m.items.append(CAssign(M.fresh("a"),
                                     Slice(d_t, Ref(t, sn), w - 1, mid),
                                     self.driver_expr(d_t, avail, 2)))
        M.combs.append((sn, t))
        M.avail.append((sn, t))

    def add_const_record(self, M):
        """Record signal with one constant field and one dynamic field."""
        rng = self.rng
        ft0 = TBits(rng.range(3, 8), signed=False, slv=rng.chance(50))
        ft1 = TLogic() if rng.chance(40) else TBits(rng.range(3, 8), signed=False, slv=False)
        rname = M.fresh("rec_t")
        rt = TRecord(rname, [Field("f0", ft0), Field("f1", ft1)])
        c_val = self.const_value(ft0)
        init_f0 = c_val if rng.chance(50) else self._diff_const_value(ft0, c_val)
        init = {"f0": init_f0, "f1": self.const_value(ft1)} if rng.chance(85) else None
        rn = self.new_signal(M, rt, init)
        avail = list(M.avail)
        M.m.items.append(CAssign(M.fresh("cr"),
                                 FieldRef(ft0, Ref(rt, rn), "f0"),
                                 Const(ft0, c_val)))
        M.m.items.append(CAssign(M.fresh("a"),
                                 FieldRef(ft1, Ref(rt, rn), "f1"),
                                 self.driver_expr(ft1, avail, 2)))
        # Expose f0 and f1 via plain signals so downstream logic uses them
        o0 = self.new_signal(M, ft0)
        o1 = self.new_signal(M, ft1)
        M.m.items.append(CAssign(M.fresh("a"), Ref(ft0, o0),
                                 FieldRef(ft0, Ref(rt, rn), "f0")))
        M.m.items.append(CAssign(M.fresh("a"), Ref(ft1, o1),
                                 FieldRef(ft1, Ref(rt, rn), "f1")))
        if self.observe.monitors:
            M.m.items.append(Monitor(M.fresh("mon"), rn))
        M.combs.extend([(o0, ft0), (o1, ft1)])
        M.avail.extend([(o0, ft0), (o1, ft1)])

    def add_multi_wait(self, M):
        """True multi-wait process (2-3 wait until rising_edge(clk) phases)."""
        rng = self.rng
        t = self.rtype()
        init = self.const_value(t) if rng.chance(60) else None
        sn = self.new_signal(M, t, init)
        avail = list(M.avail)
        n_steps = rng.range(2, 3)
        steps = []
        for _ in range(n_steps):
            steps.append([Assign(Ref(t, sn), self.expr(t, avail, 2))])
        edge = "fall" if self.sw["fall_edge"] and rng.chance(20) else "rise"
        M.m.items.append(MultiWait(M.fresh("mw"), "clk", edge, steps))
        M.regs.append((sn, t))
        M.avail.append((sn, t))

    def add_tristate(self, M):
        """Resolved signal driven by two mutually-exclusive tristate ('Z') drivers."""
        rng = self.rng
        t = TLogic() if rng.chance(35) else TBits(rng.range(4, 10), signed=False, slv=rng.chance(60))
        z_str = "Z" if isinstance(t, TLogic) else "Z" * t.w
        sn = M.fresh("tri")
        M.m.signals.append(Signal(sn, t, None, multi_driver=True))
        avail = list(M.avail)
        # Pick a boolean select condition so drivers are mutually exclusive
        sel = self.expr(TLogic(), avail, 1)
        sel_s = self.new_signal(M, TLogic())
        M.m.items.append(CAssign(M.fresh("a"), Ref(TLogic(), sel_s), sel))
        M.combs.append((sel_s, TLogic()))
        M.avail.append((sel_s, TLogic()))
        c1 = Binop(TBool(), "eq", Ref(TLogic(), sel_s), Const(TLogic(), "1"))
        c0 = Binop(TBool(), "ne", Ref(TLogic(), sel_s), Const(TLogic(), "1"))
        M.m.items.append(CCond(M.fresh("td"), Ref(t, sn),
                               [CArm(c1, self.expr(t, avail, 2))],
                               Const(t, z_str)))
        if rng.chance(50):
            # Second driver as a concurrent conditional assignment
            M.m.items.append(CCond(M.fresh("td"), Ref(t, sn),
                                   [CArm(c0, self.expr(t, avail, 2))],
                                   Const(t, z_str)))
        else:
            # Second driver as a Comb process driving 'Z' when disabled
            body = [
                Assign(Ref(t, sn), Const(t, z_str)),
                If([Arm(c0, [Assign(Ref(t, sn), self.expr(t, avail, 2))])]),
            ]
            M.m.items.append(Comb(M.fresh("tp"), None, [], body))
        M.combs.append((sn, t))
        M.avail.append((sn, t))

    def add_rejected_slice_codriver(self, M):
        """Vector signal: one slice driven by island-eligible logic, other by MultiWait."""
        rng = self.rng
        w = rng.range(6, 12)
        t = TBits(w, signed=False, slv=rng.chance(50))
        mid = w // 2
        lt = TBits(mid, t.signed, t.slv)
        ht = TBits(w - mid, t.signed, t.slv)
        init = self.const_value(t) if rng.chance(60) else None
        sn = self.new_signal(M, t, init)
        avail = list(M.avail)
        # Lower slice: island-eligible Comb or CAssign
        M.m.items.append(CAssign(M.fresh("a"),
                                 Slice(lt, Ref(t, sn), mid - 1, 0),
                                 self.driver_expr(lt, avail, 2)))
        # Upper slice: MultiWait process (islands MUST reject!)
        steps = [
            [Assign(Slice(ht, Ref(t, sn), w - 1, mid), self.expr(ht, avail, 2))],
            [Assign(Slice(ht, Ref(t, sn), w - 1, mid), self.expr(ht, avail, 2))],
        ]
        M.m.items.append(MultiWait(M.fresh("mr"), "clk", "rise", steps))
        M.regs.append((sn, t))
        M.avail.append((sn, t))

    def add_genfor(self, M, with_inst=False):
        """Generate loop (`GenFor`) with bit-indexed assignments or child instances."""
        rng = self.rng
        n = rng.range(2, 5)
        vt = TBits(n, signed=False, slv=True)
        in_s = self.new_signal(M, vt)
        M.m.items.append(CAssign(M.fresh("a"), Ref(vt, in_s),
                                 self.driver_expr(vt, list(M.avail), 2)))
        M.combs.append((in_s, vt))
        M.avail.append((in_s, vt))
        out_s = self.new_signal(M, vt)
        gv = M.fresh("gi")
        gref = Ref(TInt(0, n - 1), gv)
        if with_inst:
            leaf = self.make_comb_leaf([TLogic()], n_out=2, out_type=TLogic())
            inst_it = Inst(M.fresh("ug"), leaf.name, [
                PortMap("i0", Index(TLogic(), Ref(vt, in_s), gref)),
                PortMap("o0", Index(TLogic(), Ref(vt, out_s), gref)),
                PortMap("o1", None),  # open output inside generate!
            ])
            M.m.items.append(GenFor(M.fresh("g"), gv, 0, n - 1, [inst_it]))
        else:
            asgn = CAssign(M.fresh("ga"),
                           Index(TLogic(), Ref(vt, out_s), gref),
                           Unop(TLogic(), "not", Index(TLogic(), Ref(vt, in_s), gref)))
            M.m.items.append(GenFor(M.fresh("g"), gv, 0, n - 1, [asgn]))
        M.combs.append((out_s, vt))
        M.avail.append((out_s, vt))

    def instantiate_with_v2_ports(self, M, child, src_hint=None):
        """Instantiate `child`, exercising slice, constant, and `open` port maps."""
        rng = self.rng
        ports = []
        outs = []
        out_ports = [cp for cp in child.ports if cp.dir == "out"]
        for cp in child.ports:
            if cp.name == "clk" or (self.reset and cp.name == self.reset[0]):
                ports.append(PortMap(cp.name, Ref(TLogic(), cp.name)))
            elif cp.dir == "in":
                if src_hint is not None and src_hint[1] == cp.t:
                    actual = Ref(cp.t, src_hint[0])
                    src_hint = None
                elif self.sw["port_const"] and rng.chance(18):
                    actual = self.const(cp.t)
                elif (self.sw["port_slice"] and isinstance(cp.t, TBits)
                      and rng.chance(30)):
                    wider = [(n, ty) for n, ty in M.avail
                             if isinstance(ty, TBits) and ty.signed == cp.t.signed
                             and ty.slv == cp.t.slv and ty.w > cp.t.w]
                    if wider:
                        wn, wty = rng.choice(wider)
                        lo = rng.range(0, wty.w - cp.t.w)
                        actual = Slice(cp.t, Ref(wty, wn), lo + cp.t.w - 1, lo)
                    else:
                        actual = self._pick_or_make_input(M, cp.t)
                else:
                    actual = self._pick_or_make_input(M, cp.t)
                ports.append(PortMap(cp.name, actual))
            else:
                # Output port: leave secondary outputs `open` sometimes, or map to a slice!
                if len(out_ports) > 1 and cp.name != out_ports[0].name and self.sw["port_open"] and rng.chance(55):
                    ports.append(PortMap(cp.name, None))
                elif (self.sw["port_slice"] and isinstance(cp.t, TBits)
                      and cp.t.w <= 16 and rng.chance(25)):
                    # Map output port to the lower slice of a wider signal; constant drives upper slice
                    extra = rng.range(2, 4)
                    wt = TBits(cp.t.w + extra, cp.t.signed, cp.t.slv)
                    hi_t = TBits(extra, cp.t.signed, cp.t.slv)
                    wn = self.new_signal(M, wt)
                    M.m.items.append(CAssign(M.fresh("cs"),
                                             Slice(hi_t, Ref(wt, wn), wt.w - 1, cp.t.w),
                                             self.const(hi_t)))
                    ports.append(PortMap(cp.name, Slice(cp.t, Ref(wt, wn), cp.t.w - 1, 0)))
                    outs.append((wn, wt))
                else:
                    n = self.new_signal(M, cp.t)
                    outs.append((n, cp.t))
                    ports.append(PortMap(cp.name, Ref(cp.t, n)))
        M.m.items.append(Inst(M.fresh("u"), child.name, ports))
        for n, t in outs:
            M.combs.append((n, t))
            M.avail.append((n, t))
        return outs

    def _pick_or_make_input(self, M, t):
        same = [n for n, ty in M.avail if ty == t]
        if same and self.rng.chance(70):
            return Ref(t, self.rng.choice(same))
        n = self.new_signal(M, t)
        M.m.items.append(CAssign(M.fresh("a"), Ref(t, n),
                                 self.driver_expr(t, list(M.avail), 2)))
        M.combs.append((n, t))
        M.avail.append((n, t))
        return Ref(t, n)

    def add_comb_leaf_chain(self, M):
        """Chain: reg_inst_A -> comb_leaf_1 -> comb_leaf_2 -> reg_inst_B."""
        rng = self.rng
        t = TBits(rng.range(4, 12), signed=False, slv=rng.chance(40))
        reg_a = self.make_tiny_reg(t)
        leaf1 = self.make_comb_leaf([t, TLogic()], n_out=2)
        leaf2 = self.make_comb_leaf([t], n_out=2)
        reg_b = self.make_tiny_reg(t)
        outs_a = self.instantiate_with_v2_ports(M, reg_a)
        hint = outs_a[0] if outs_a and outs_a[0][1] == t else None
        outs_1 = self.instantiate_with_v2_ports(M, leaf1, src_hint=hint)
        hint = outs_1[0] if outs_1 and outs_1[0][1] == t else None
        outs_2 = self.instantiate_with_v2_ports(M, leaf2, src_hint=hint)
        hint = outs_2[0] if outs_2 and outs_2[0][1] == t else None
        self.instantiate_with_v2_ports(M, reg_b, src_hint=hint)

    def add_many_instances(self, M):
        """olo-shaped profile: 20-40 tiny instances (comb leaves + tiny regs + genfor)."""
        rng = self.rng
        t = TBits(rng.range(4, 8), signed=False, slv=rng.chance(50))
        leaf_a = self.make_comb_leaf([t], n_out=2)
        leaf_b = self.make_comb_leaf([t, t], n_out=1)
        reg_a = self.make_tiny_reg(t)
        # 20-40 tiny instances total: e.g. 2 genfor loops of 4-6 bit leaves + 14-26 direct tiny instances
        n_direct = rng.range(18, 30)
        prev = None
        for idx in range(n_direct):
            kind = rng.weighted([("leaf_a", 45), ("leaf_b", 20), ("reg_a", 35)])
            child = leaf_a if kind == "leaf_a" else (leaf_b if kind == "leaf_b" else reg_a)
            outs = self.instantiate_with_v2_ports(M, child, src_hint=prev)
            if outs and outs[0][1] == t:
                prev = outs[0]
        # Plus 1-2 generate loops of bit-level comb leaves (4-8 more instances)
        for _ in range(rng.range(1, 2)):
            self.add_genfor(M, with_inst=True)

    # -------------------------------------------------------- override ff_procs & module
    def ff_procs(self, M):
        rng = self.rng
        regs = rng.shuffle(list(M.regs))
        avail = list(M.avail)
        while regs:
            k = rng.range(1, min(3, len(regs)))
            group, regs = regs[:k], regs[k:]
            edge = "fall" if self.sw["fall_edge"] and rng.chance(20) else "rise"
            style = self._pick_ff_style()
            reset = None
            if self.reset:
                rbody = [Assign(Ref(t, n), self.const(t)) for n, t in group
                         if rng.chance(90)]
                reset = Reset(self.reset[0], self.reset[1], "sync", rbody)
            body = self.block(group, avail, self.p["depth"], 2)
            M.m.items.append(FF(M.fresh("p"), "clk", edge, reset, [], body, style=style))

    def module(self, name, depth):
        rng = self.rng
        p = self.p
        M = gen_v1._Mod(name)
        m = M.m
        m.ports.append(Port("clk", "in", TLogic()))
        if self.reset:
            m.ports.append(Port(self.reset[0], "in", TLogic()))
        for _ in range(rng.range(*p["n_in"])):
            pn = M.fresh("i")
            t = self.rtype()
            m.ports.append(Port(pn, "in", t))
            M.avail.append((pn, t))
        for _ in range(rng.range(*p["n_reg"])):
            t = self.rtype()
            init = self.const_value(t) if rng.chance(p["init"]) else None
            n = self.new_signal(M, t, init)
            M.regs.append((n, t))
            M.avail.append((n, t))

        # Regular comb nodes
        for _ in range(rng.range(*p["n_comb"])):
            self.comb_node(M)

        # V2-specific patterns at top (and selected sub-levels)
        if depth == 0:
            if self.profile == "many":
                self.add_many_instances(M)
            if self.sw["const_whole"]:
                self.add_const_whole(M)
            if self.sw["const_bit"]:
                self.add_const_bit(M)
            if self.sw["const_slice"]:
                self.add_const_slice(M)
            if self.sw["const_rec"]:
                self.add_const_record(M)
            if self.sw["multi_wait"]:
                self.add_multi_wait(M)
            if self.sw["tristate"]:
                self.add_tristate(M)
            if self.sw["reject_slice"]:
                self.add_rejected_slice_codriver(M)
            if self.sw["genfor"]:
                self.add_genfor(M, with_inst=rng.chance(60))
            if self.sw["comb_chain"] and self.profile != "many":
                self.add_comb_leaf_chain(M)
        elif depth == 1:
            if self.sw["const_bit"] and rng.chance(40):
                self.add_const_bit(M)
            if self.sw["genfor"] and rng.chance(35):
                self.add_genfor(M, with_inst=rng.chance(50))

        # Recursive children up to hier_depth (3-5 levels!)
        if depth < p["hier_depth"] and self.profile != "many":
            n_ch = 1 if depth >= 2 else rng.range(*p["children"])
            for _ in range(n_ch):
                self.n_mod += 1
                cname = "m%d" % self.n_mod
                child = self.module(cname, depth + 1)
                self.instantiate_with_v2_ports(M, child)

        # FF processes (only for regs created above; exclude MultiWait/reject_slice regs!)
        ff_regs = [r for r in M.regs if not any(
            isinstance(it, MultiWait) and r[0] in ir.item_rw(it)[1] for it in m.items
        )]
        orig_regs = M.regs
        M.regs = ff_regs
        self.ff_procs(M)
        M.regs = orig_regs

        self.outputs(M)

        # In-module monitors on internal signals of EVERY level!
        if self.observe.monitors:
            cands = M.regs + M.combs
            if cands:
                k = min(len(cands), rng.range(1, 3) if depth > 0 else rng.range(2, 4))
                for n, _ in rng.sample(cands, k):
                    m.items.append(Monitor(M.fresh("mon"), n))

        rng.shuffle(m.items)
        self.modules.append(m)
        return m


def generate(seed, profile=None):
    return V2Generator(seed, profile=profile).generate()
