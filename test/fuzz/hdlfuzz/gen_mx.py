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


"""Tier M1: mixed-language designs (VHDL and SystemVerilog) with an oracle.

A case is a hierarchy of two or three levels whose languages alternate (a
VHDL top with SystemVerilog children and VHDL grandchildren, or the
reverse), connected by in, out and inout ports of std_logic /
std_logic_vector on the VHDL side and wire / logic on the SystemVerilog
side.  The same IR is printed twice:

  m<k>.vhd / m<k>.sv     the mixed design (each module in its language)
  or_m<k>.sv             the oracle: every module in SystemVerilog

The oracle does not depend on the mixed-language code of the simulator,
so a value both engines get wrong at a language boundary still differs.
Every module prints all its probe bits every nanosecond at +500 ps
("FZS <ps> <module> <v> <v> ..."; VHDL prints the std_logic character,
SystemVerilog %v); every event of the design is at a whole nanosecond, so
the samples are the end-of-time-step values.  mxrun.py maps both forms to
one std_logic letter and compares.

Value mapping (FORMAT.md "M1 cases"; nvc's VERILOG package, to_verilog
and to_vhdl): '0'/'1' <-> St0/St1, 'L'/'H' <-> a 0/1 weaker than strong
(pull or weak), 'Z' <-> HiZ, 'X' <-> StX.  The generator keeps only
constructs where the two languages agree exactly:

  * no 'U', 'W' or '-' is ever driven; VHDL signals and ports have
    explicit defaults ('Z' for nets, '0' for registers);
  * all weak drivers of one electrical node have one polarity (no pull1
    against weak0 or 'H' against 'L': Verilog orders pull over weak,
    std_logic does not), so 'W' / weak x never occurs;
  * drivers with a non-strong strength drive constants or clean data only
    (no x with a strength range);
  * enables, resets and clocks are clean (only 0/1: stimulus, registers
    and logic of clean signals); VHDL reads every other value through
    to_x01z, which is what a Verilog expression sees (strength dropped,
    'U'/'W' are x);
  * VHDL port mode rules hold in both languages: the inside of an `in`
    port and the outside of an `out` port never drive its node;
  * no zero-delay loop (a rank per node), and no register reads data
    that changes on its own clock edge across a module boundary (a phase
    label per node: S stimulus, P posedge, N negedge), because the delta
    in which a clock crosses a language boundary is not defined;
  * stimulus changes at 2, 3, 7 or 8 ns into the 10 ns period, clock edges
    at 5 (rising) and 0 (falling).
"""

import json
import os

from . import prng

PERIOD = 10000             # ps
HALF = PERIOD // 2
SAMPLE_OFF = 500           # ps after every whole ns
STIM_OFFS = (2000, 3000, 7000, 8000)
MAX_PROBES = 12
FORMAT = 1
TIER = "M1"


class UF:
    def __init__(self):
        self.p = {}

    def find(self, k):
        p = self.p
        while p.setdefault(k, k) != k:
            p[k] = p[p[k]]
            k = p[k]
        return k

    def union(self, a, b):
        ra, rb = self.find(a), self.find(b)
        if ra != rb:
            self.p[ra] = rb


def direction_rule(pairs, conns):
    """Port mode rule shared by the generator and check().  pairs: the
    unions (a, b, tag) of the port maps; conns: (tag, dir, [(inside bit,
    outside bit)]) of every in and out port connection.  The mixed design
    passes an in port inward and an out port outward only, the oracle
    merges both sides into one net, so the two agree when, with that one
    connection cut, every driver of the node is on the side the port
    reads from: outside for in, inside for out (and the cut separates
    the sides: no second path between them).  Returns ok(bit): may a
    driver drive this bit."""
    full = UF()
    for a, b, _ in pairs:
        full.union(a, b)
    rules = {}
    for tag, d, bits in conns:
        cut = UF()
        for a, b, t in pairs:
            if t != tag:
                cut.union(a, b)
        for inside, outside in bits:
            ri, ro = cut.find(inside), cut.find(outside)
            rules.setdefault(full.find(inside), []).append(
                (cut, ri if d == "out" else ro, ri != ro))

    def ok(key):
        for cut, allowed, sep in rules.get(full.find(key), ()):
            if not sep or cut.find(key) != allowed:
                return False
        return True
    return ok


class Gen:
    def __init__(self, seed):
        self.seed = seed
        self.rng = prng.Rng(seed)
        self.mods = {}          # name -> module dict
        self.order = []         # creation order
        self.parent = {}        # module -> parent module
        self.uf = {}
        self.pairs = []         # (a, b, tag) of every union
        self.dconns = []        # (tag, dir, bits) of in / out ports
        self.features = set()

    # ------------------------------------------------------------ nodes

    def find(self, k):
        while self.uf.setdefault(k, k) != k:
            self.uf[k] = self.uf[self.uf[k]]
            k = self.uf[k]
        return k

    def union(self, a, b, tag=None):
        self.pairs.append((a, b, tag))
        ra, rb = self.find(a), self.find(b)
        if ra != rb:
            self.uf[ra] = rb

    def subtree(self, root):
        out = {root}
        for m in self.order:
            p = m
            while p in self.parent:
                p = self.parent[p]
                if p == root:
                    out.add(m)
                    break
        return out

    # -------------------------------------------------------- structure

    def new_module(self, lang, parent=None, kind="normal"):
        name = "m%d" % len(self.order)
        m = {"name": name, "lang": lang, "kind": kind, "ports": [],
             "sigs": [], "items": [], "insts": [], "probes": [],
             "top": parent is None}
        self.mods[name] = m
        self.order.append(name)
        if parent is not None:
            self.parent[name] = parent
        return m

    def sig(self, m, name):
        for s in m["sigs"] + m["ports"]:
            if s["name"] == name:
                return s
        raise KeyError(name)

    def add_sig(self, m, kind, w, **kw):
        n = sum(1 for s in m["sigs"] if s["kind"] == kind)
        prefix = {"bus": "b", "reg": "r", "cmb": "c", "stim": "st",
                  "out": "o"}[kind]
        s = dict(name="%s%d" % (prefix, n), w=w, kind=kind, **kw)
        m["sigs"].append(s)
        return s

    def structure(self):
        r = self.rng.fork("structure")
        top_lang = r.choice(["vhdl", "sv"])
        other = {"vhdl": "sv", "sv": "vhdl"}
        depth = r.weighted([(2, 35), (3, 65)])
        top = self.new_module(top_lang)
        self.top = top
        # top signals: clock, reset, clean stimulus, driven buses
        top["sigs"].append(dict(name="clk", w=1, kind="clk", clean=True))
        self.has_rst = r.chance(70)
        if self.has_rst:
            top["sigs"].append(dict(name="rst", w=1, kind="stim",
                                    clean=True, init="1"))
        for _ in range(r.range(1, 3)):
            self.add_sig(top, "stim", r.choice([1, 1, 2, 3, 4]), clean=True)
        for _ in range(r.range(1, 2)):
            self.add_sig(top, "bus", r.choice([1, 2, 3, 4, 6]), bdrv=True)
        self.locals(r, top)
        l1 = []
        for _ in range(r.range(1, 2)):
            kind = "normal"
            if top_lang == "vhdl" and r.chance(12):
                kind = "short"
            l1.append(self.child(r, top, other[top_lang], kind))
        if depth == 3:
            cands = [c for c in l1 if c["kind"] == "normal"]
            for i, c in enumerate(cands):
                n = r.range(1 if i == 0 else 0, 2)
                for _ in range(n):
                    kind = "normal"
                    if c["lang"] == "vhdl" and r.chance(12):
                        kind = "short"
                    self.child(r, c, other[c["lang"]], kind)
        self.features.add("top:" + top_lang)
        self.features.add("depth:%d" % (3 if any(
            self.parent.get(self.parent.get(m)) for m in self.order) else 2))

    def locals(self, r, m):
        for _ in range(r.range(0, 2)):
            self.add_sig(m, "bus", r.choice([1, 1, 2, 3, 4, 5]))
        for _ in range(r.range(1, 2)):
            self.add_sig(m, "reg", r.choice([1, 1, 2, 3]),
                         edge=r.choice(["pos", "neg"]), clean=r.chance(45))
        for _ in range(r.range(0, 1)):
            self.add_sig(m, "cmb", r.choice([1, 2]), clean=r.chance(40))

    def readable_for_in(self, p):
        """Signals of the parent that may be the actual of an `in` port."""
        return [s for s in p["sigs"] + p["ports"]
                if s["kind"] != "clk" and s["name"] != "clk" and
                s.get("dir", "in") in ("in", "inout") and
                not s.get("alias")]

    def child(self, r, p, lang, kind):
        c = self.new_module(lang, p["name"], kind)
        label = "u%s" % c["name"][1:]
        inst = {"mod": c["name"], "label": label, "conns": [],
                "entity": lang == "vhdl" or r.chance(30)}
        p["insts"].append(inst)
        if kind == "short":
            # Verilog module whose two ports are one net (port aliasing):
            # module mK(.pa(w), .pb(w)); shorts two nets of the parent
            self.features.add("short")
            buses = [s for s in p["sigs"] if s["kind"] == "bus"]
            buses += [s for s in p["ports"] if s["dir"] == "inout"]
            # vectors: "sorry, inout ports in port expressions are not
            # supported"
            w = 1
            a = self.fresh_or(r, p, buses, w)
            b = self.fresh_or(r, p, [s for s in buses if s is not a], w)
            c["sigs"].append(dict(name="w", w=w, kind="bus"))
            for pn, act in (("pa", a), ("pb", b)):
                port = dict(name=pn, w=w, kind="port", dir="inout",
                            alias="w")
                c["ports"].append(port)
                self.connect(r, p, c, inst, port, act)
            for i in range(w):
                self.union((c["name"], "pa", i), (c["name"], "w", i))
                self.union((c["name"], "pb", i), (c["name"], "w", i))
            return c
        clk = dict(name="clk", w=1, kind="port", dir="in", clean=True,
                   vkind="wire")
        c["ports"].append(clk)
        self.connect(r, p, c, inst, clk, self.sig(p, "clk"), whole=True)
        if any(s["name"] == "rst" for s in p["sigs"] + p["ports"]) and \
                r.chance(65):
            rst = dict(name="rst", w=1, kind="port", dir="in", clean=True,
                       vkind="wire")
            c["ports"].append(rst)
            self.connect(r, p, c, inst, rst, self.sig(p, "rst"), whole=True)
        self.locals(r, c)
        for k in range(r.range(2, 5)):
            d = r.weighted([("in", 30), ("out", 25), ("inout", 45)])
            name = "p%d" % k
            if d == "in":
                act = r.choice(self.readable_for_in(p))
                w = r.range(1, min(5, act["w"]))
                port = dict(name=name, w=w, kind="port", dir="in",
                            vkind=r.choice(["wire", "logic"]))
                self.connect(r, p, c, inst, port, act)
            elif d == "out":
                passthru = [s for s in p["ports"] if s["dir"] == "out" and
                            not s.get("bound") and not p["top"]]
                if passthru and r.chance(35):
                    act = r.choice(passthru)
                    act["bound"] = True
                    w = act["w"]
                    plan = act["plan"]
                    # the parent's port is now driven by the port map
                    act["vkind"] = "wire"
                    act.pop("vinit", None)
                else:
                    w = r.choice([1, 1, 2, 3, 4])
                    act = self.add_sig(p, "out", w)
                    plan = self.out_plan(r, lang)
                port = dict(name=name, w=w, kind="port", dir="out",
                            plan=plan, clean=plan["how"] != "dirty",
                            vkind="logic" if plan["how"] == "port" else
                            "wire")
                if plan["how"] == "port":
                    port["edge"] = plan["edge"]
                    if lang == "sv" and r.chance(50):
                        port["vinit"] = True
                        self.features.add("varinit")
                if act["kind"] == "out":
                    act["clean"] = port["clean"]
                    act["src"] = c["name"]
                self.connect(r, p, c, inst, port, act, whole=True)
            else:
                buses = [s for s in p["sigs"] if s["kind"] == "bus"]
                buses += [s for s in p["ports"] if s["dir"] == "inout" and
                          not s.get("alias")]
                act = self.fresh_or(r, p, buses, r.choice([1, 1, 2, 3, 4]))
                w = r.range(1, min(5, act["w"]))
                port = dict(name=name, w=w, kind="port", dir="inout",
                            vkind="wire")
                self.connect(r, p, c, inst, port, act)
        return c

    def out_plan(self, r, lang):
        how = r.weighted([("dirty", 50), ("assign", 25), ("port", 25)])
        plan = {"how": how}
        if how == "port":
            plan["edge"] = r.choice(["pos", "neg"])
        return plan

    def fresh_or(self, r, p, buses, w):
        if buses and r.chance(70):
            return r.choice(buses)
        return self.add_sig(p, "bus", w)

    def connect(self, r, p, c, inst, port, act, whole=False):
        if not any(x is port for x in c["ports"]):
            c["ports"].append(port)
        w = port["w"]
        if whole or act["w"] == w:
            lo = 0
        else:
            lo = r.range(0, act["w"] - w)
            self.features.add("slice")
        port["actual_clean"] = act.get("clean", False)
        conn = {"port": port["name"], "sig": act["name"], "lo": lo,
                "hi": lo + w - 1, "whole": act["w"] == w}
        inst["conns"].append(conn)
        if port["dir"] == "in" and port["name"] not in ("clk", "rst"):
            port["clean"] = act.get("clean", False)
        tag = (c["name"], port["name"])
        bits = []
        for i in range(w):
            self.union((p["name"], act["name"], lo + i),
                       (c["name"], port["name"], i), tag)
            bits.append(((c["name"], port["name"], i),
                         (p["name"], act["name"], lo + i)))
        if port["dir"] in ("in", "out"):
            self.dconns.append((tag, port["dir"], bits))

    # ------------------------------------------------------- node facts

    def bits(self, m, s):
        return [self.find((m["name"], s["name"], i)) for i in range(s["w"])]

    def node_facts(self):
        r = self.rng.fork("nodes")
        self.nodes = {}
        for mn in self.order:
            m = self.mods[mn]
            for s in m["sigs"] + m["ports"]:
                for i in range(s["w"]):
                    n = self.find((mn, s["name"], i))
                    f = self.nodes.setdefault(n, dict(
                        members=[], cons=[], src=None, label=None,
                        rank=r.range(1, 1000), pol=None, drivers=0,
                        weak=0))
                    f["members"].append((mn, s["name"], i))
        # designated single sources and constraints
        for mn in self.order:
            m = self.mods[mn]
            for s in m["sigs"] + m["ports"]:
                for i in range(s["w"]):
                    f = self.nodes[self.find((mn, s["name"], i))]
                    k = s["kind"]
                    if k in ("clk", "stim"):
                        f["src"] = ("stim", mn)
                        f["label"] = "S"
                        f["rank"] = 0
                    elif k == "reg":
                        f["src"] = ("reg", mn)
                        f["label"] = "P" if s["edge"] == "pos" else "N"
                        f["rank"] = 0
                    elif k == "cmb":
                        f["src"] = ("cmb", mn)
                    elif k == "port" and s["dir"] == "out" and \
                            s["plan"]["how"] != "dirty" and \
                            not s.get("bound"):
                        f["src"] = ("cout", mn)
                        if s["plan"]["how"] == "port":
                            f["label"] = "P" if s["edge"] == "pos" else "N"
                            f["rank"] = 0
                    elif k == "bus" and s.get("bdrv"):
                        f["label"] = "S"
                        f["bdrv"] = True
                    if k == "port" and s["dir"] in ("in", "out"):
                        f["cons"].append((s["dir"], mn))
        for n, f in sorted(self.nodes.items()):
            if f["label"] is None:
                f["label"] = r.weighted([("S", 40), ("P", 30), ("N", 30)])
            if f["src"] is None:
                f["pol"] = r.weighted([(None, 40), ("0", 30), ("1", 30)])
        self.drive_ok = direction_rule(self.pairs, self.dconns)

    def bus_target_ok(self, key):
        f = self.nodes[self.find(key)]
        return f["src"] is None and self.drive_ok(key)

    # ------------------------------------------------------------ items

    def readable(self, m):
        """Signals of module m that may be read as data."""
        return [s for s in m["sigs"] + m["ports"]
                if s["kind"] != "clk" and s["name"] != "clk" and
                s.get("dir", "in") != "out" and not s.get("alias")]

    def is_clean(self, m, s):
        if s["kind"] in ("stim", "reg", "cmb"):
            return bool(s.get("clean"))
        if s["kind"] == "out":
            return bool(s.get("clean"))
        if s["kind"] == "port" and s["dir"] == "in":
            return bool(s.get("clean"))
        return False

    def src_ok(self, m, s, lo, hi, labels, max_rank, edge=None):
        for i in range(lo, hi + 1):
            f = self.nodes[self.find((m["name"], s["name"], i))]
            if f["label"] not in labels:
                return False
            if f["rank"] >= max_rank:
                return False
        return True

    def leaf(self, r, m, w, labels, max_rank, clean, edge=None,
             same=None):
        """A slice of width w of a readable signal, or None."""
        cands = []
        for s in self.readable(m):
            if clean and not self.is_clean(m, s):
                continue
            if s["w"] < w:
                continue
            for lo in range(0, s["w"] - w + 1):
                if self.src_ok(m, s, lo, lo + w - 1, labels, max_rank):
                    cands.append((s, lo))
                elif same and s["kind"] == "reg" and s["edge"] == same:
                    # a register of the same edge in the same module:
                    # read directly, no boundary between them
                    cands.append((s, lo))
        if not cands:
            return None
        s, lo = r.choice(cands)
        return {"o": "ref", "sig": s["name"], "lo": lo, "hi": lo + w - 1}

    def expr(self, r, m, w, labels, max_rank, clean, depth=2, const=True,
             same=None):
        if const and r.chance(10 if clean else 15):
            alpha = "01" if clean else "01XZ"
            return {"o": "c", "v": r.bits(w, alpha)}
        if depth > 0 and r.chance(45):
            op = r.choice(["and", "or", "xor", "not"])
            a = self.expr(r, m, w, labels, max_rank, clean, depth - 1,
                          False, same)
            if a is None:
                return self.expr(r, m, w, labels, max_rank, clean, 0,
                                 const, same)
            if op == "not":
                return {"o": "not", "a": a}
            b = self.expr(r, m, w, labels, max_rank, clean, depth - 1,
                          False, same)
            if b is None:
                return {"o": "not", "a": a}
            return {"o": op, "a": a, "b": b}
        e = self.leaf(r, m, w, labels, max_rank, clean, same=same)
        if e is None and const:
            return {"o": "c", "v": r.bits(w, "01" if clean else "01XZ")}
        return e

    def ff_labels(self, edge):
        return ("S", "N") if edge == "pos" else ("S", "P")

    def gen_ff(self, r, m, q, edge, port=False):
        labels = self.ff_labels(edge)
        clean = bool(q.get("clean"))
        d = self.expr(r, m, q["w"], labels, 10 ** 9, clean, same=edge)
        if d is None:
            d = {"o": "not", "a": {"o": "ref", "sig": q["name"], "lo": 0,
                                   "hi": q["w"] - 1}}
        rst = None
        if any(s["name"] == "rst" for s in m["sigs"] + m["ports"]) and \
                r.chance(55):
            rst = {"o": "ref", "sig": "rst", "lo": 0, "hi": 0}
        it = {"k": "ff", "q": q["name"], "edge": edge, "d": d, "rst": rst,
              "rv": r.bits(q["w"], "01")}
        if port:
            it["port"] = True
        m["items"].append(it)
        self.features.add("ff:" + edge)

    def gen_singles(self):
        r = self.rng.fork("singles")
        for mn in self.order:
            m = self.mods[mn]
            for s in list(m["sigs"]):
                if s["kind"] == "reg":
                    self.gen_ff(r, m, s, s["edge"])
                elif s["kind"] == "cmb":
                    bits = self.bits(m, s)
                    n = min(self.nodes[b]["rank"] for b in bits)
                    labs = {self.nodes[b]["label"] for b in bits}
                    labels = ("S",) + tuple(labs) if len(labs) == 1 \
                        else ("S",)
                    e = self.expr(r, m, s["w"], labels, n,
                                  bool(s.get("clean")))
                    m["items"].append({"k": "tri", "t": self.whole(s),
                                       "en": None, "d": e})
            for s in m["ports"]:
                if s["dir"] != "out" or s.get("bound"):
                    continue
                plan = s["plan"]
                if plan["how"] == "port":
                    self.gen_ff(r, m, s, plan["edge"], port=True)
                elif plan["how"] == "assign":
                    bits = self.bits(m, s)
                    n = min(self.nodes[b]["rank"] for b in bits)
                    labs = {self.nodes[b]["label"] for b in bits}
                    labels = ("S",) + tuple(labs) if len(labs) == 1 \
                        else ("S",)
                    e = self.expr(r, m, s["w"], labels, n, True)
                    m["items"].append({"k": "tri", "t": self.whole(s),
                                       "en": None, "d": e})
            if m["top"]:
                self.stimulus(r, m)

    def whole(self, s):
        return {"sig": s["name"], "lo": 0, "hi": s["w"] - 1}

    def bus_sigs(self, m):
        out = []
        for s in m["sigs"] + m["ports"]:
            if s["kind"] in ("bus", "out") or (s["kind"] == "port" and
                                                s["dir"] in ("inout", "out")):
                if s["kind"] == "port" and s.get("alias"):
                    continue
                out.append(s)
        return out

    def gen_buses(self):
        r = self.rng.fork("buses")
        for mn in self.order:
            m = self.mods[mn]
            sv = m["lang"] == "sv"
            for s in self.bus_sigs(m):
                bits = self.bits(m, s)
                okbits = [i for i in range(s["w"])
                          if self.bus_target_ok((mn, s["name"], i))]
                if not okbits:
                    continue
                if sv and s["kind"] == "bus" and r.chance(20):
                    # tri0 / tri1 net: a pull on every bit
                    pols = {self.nodes[b]["pol"] for b in bits}
                    if len(pols) == 1 and None not in pols and \
                            all(self.bus_target_ok((mn, s["name"], i))
                                for i in range(s["w"])):
                        s["net"] = "tri1" if pols == {"1"} else "tri0"
                        for b in bits:
                            self.nodes[b]["weak"] += 1
                        self.features.add("net:" + s["net"])
                for _ in range(r.weighted([(0, 15), (1, 40), (2, 35),
                                           (3, 10)])):
                    self.gen_driver(r, m, s, bits, okbits)

    def runs(self, okbits):
        """Contiguous runs of drivable bit indexes."""
        out, cur = [], []
        for i in okbits:
            if cur and i == cur[-1] + 1:
                cur.append(i)
            else:
                if cur:
                    out.append(cur)
                cur = [i]
        if cur:
            out.append(cur)
        return out

    def gen_driver(self, r, m, s, bits, okbits):
        sv = m["lang"] == "sv"
        run = r.choice(self.runs(okbits))
        a = r.choice(run)
        b = r.choice([x for x in run if x >= a])
        lo, hi = a, b
        w = hi - lo + 1
        nodes = [self.nodes[bits[i]] for i in range(lo, hi + 1)]
        labs = {f["label"] for f in nodes}
        lab = labs.pop() if len(labs) == 1 else None
        labels = ("S", lab) if lab else ("S",)
        rank = min(f["rank"] for f in nodes)
        t = {"sig": s["name"], "lo": lo, "hi": hi}
        pols = {f["pol"] for f in nodes}
        pol = pols.pop() if len(pols) == 1 else None
        # a jumper module has no clock for a clocked driver
        kinds = [("tri", 50),
                 ("ptri", 15 if lab in ("P", "N") and m["kind"] != "short"
                  else 0),
                 ("weak", 20 if pol is not None and w == 1 else 0)]
        if sv:
            kinds += [("bufif", 12 if w == 1 else 0),
                      ("mixs", 8 if pol is not None and w == 1 else 0)]
        kind = r.weighted(kinds)
        if kind == "tri":
            en = None
            if r.chance(80):
                en = self.expr(r, m, 1, labels, rank, True, 1, False)
            d = self.expr(r, m, w, labels, rank, False)
            if en is None and d["o"] == "c" and "Z" not in d["v"] and \
                    r.chance(50):
                d = {"o": "c", "v": r.bits(w, "01XZZZ")}
            m["items"].append({"k": "tri", "t": t, "en": en, "d": d})
        elif kind == "ptri":
            edge = "pos" if lab == "P" else "neg"
            fl = self.ff_labels(edge)
            en = self.expr(r, m, 1, fl, 10 ** 9, True, 1, False)
            d = self.expr(r, m, w, fl, 10 ** 9, False)
            if en is None:
                en = {"o": "c", "v": "1"}
            m["items"].append({"k": "ptri", "t": t, "edge": edge, "en": en,
                               "d": d})
            self.features.add("ptri")
        elif kind == "weak":
            en = None
            if r.chance(50):
                en = self.expr(r, m, 1, labels, rank, True, 1, False)
            form = "vhdl"
            if sv:
                forms = [("wassign", 30), ("passign", 30)]
                if en is None:
                    forms.append(("prim", 50))
                form = r.weighted(forms)
            m["items"].append({"k": "weak", "t": t, "v": pol, "en": en,
                               "form": form})
            self.features.add("weak:" + form)
        elif kind == "bufif":
            en = self.expr(r, m, 1, labels, rank, True, 1, False)
            if en is None:
                en = {"o": "c", "v": "1"}
            d = self.expr(r, m, 1, labels, rank, False, 1, True)
            m["items"].append({"k": "bufif", "t": t, "en": en, "d": d,
                               "inv": r.chance(50)})
            self.features.add("bufif")
        else:
            en = self.expr(r, m, 1, labels, rank, True, 1, False)
            if en is None:
                en = {"o": "c", "v": "1"}
            d = self.expr(r, m, 1, labels, rank, True, 1, True)
            weakv = pol
            weaks = r.choice(["pull", "weak"])
            st = {"0": "strong" if weakv == "1" else weaks,
                  "1": "strong" if weakv == "0" else weaks}
            m["items"].append({"k": "mixs", "t": t, "en": en, "d": d,
                               "s0": st["0"], "s1": st["1"]})
            self.features.add("mixs")
        for f in nodes:
            f["drivers"] += 1
            if kind in ("weak", "mixs"):
                f["weak"] += 1

    # -------------------------------------------------------- stimulus

    def stimulus(self, r, m):
        self.cycles = r.range(10, 18)
        self.end_ps = self.cycles * PERIOD + 4000
        ev = []
        if self.has_rst:
            t = r.range(1, 2) * PERIOD + r.choice(STIM_OFFS)
            ev.append((t, "rst", "0"))
        for s in m["sigs"]:
            if s["kind"] == "stim" and s["name"] != "rst":
                for c in range(self.cycles):
                    if r.chance(55):
                        ev.append((c * PERIOD + r.choice(STIM_OFFS),
                                   s["name"], r.bits(s["w"], "01")))
            elif s["kind"] == "bus" and s.get("bdrv"):
                bits = self.bits(m, s)
                pol = [self.nodes[b]["pol"] for b in bits]
                for c in range(self.cycles):
                    if r.chance(60):
                        v = ""
                        for p in reversed(pol):     # literal: MSB first
                            al = "01ZZZX"
                            if p is not None:
                                al += "HZ" if p == "1" else "LZ"
                            v += r.choice(al)
                        ev.append((c * PERIOD + r.choice(STIM_OFFS),
                                   s["name"], v))
                for b in bits:
                    self.nodes[b]["drivers"] += 1
        ev.sort()
        # one event per signal and time (the last one wins otherwise)
        seen, out = set(), []
        for t, n, v in ev:
            if (t, n) not in seen:
                seen.add((t, n))
                out.append([t, n, v])
        m["stim"] = out

    # ---------------------------------------------------------- probes

    def probes(self):
        r = self.rng.fork("probes")
        for mn in self.order:
            m = self.mods[mn]
            cands = []
            for s in m["ports"]:
                if s.get("alias") or s["name"] == "clk":
                    continue
                role = s["dir"]
                for i in range(s["w"]):
                    cands.append((0, s["name"], i, role))
            for s in m["sigs"]:
                if s["kind"] == "clk":
                    continue
                role = "onet" if s["kind"] == "out" else s["kind"]
                pri = 1 if role in ("bus", "onet") else 2
                for i in range(s["w"]):
                    cands.append((pri, s["name"], i, role))
            cands.sort(key=lambda x: x[0])
            first = [c for c in cands if c[0] < 2]
            rest = [c for c in cands if c[0] == 2]
            r.shuffle(rest)
            pick = (first + rest)[:MAX_PROBES]
            m["probes"] = [{"sig": n, "bit": i, "role": role}
                           for _, n, i, role in pick]

    # ------------------------------------------------------------- main

    def generate(self):
        self.structure()
        self.node_facts()
        self.gen_singles()
        self.gen_buses()
        self.probes()
        for mn in self.order:
            m = self.mods[mn]
            for it in m["items"]:
                self.features.add("item:" + it["k"])
            for s in m["ports"]:
                self.features.add("port:%s:%s" % (m["lang"], s["dir"]))
        files = [mn for mn in reversed(self.order)]
        return {"seed": self.seed, "tier": TIER,
                "top": self.top["name"], "top_lang": self.top["lang"],
                "period_ps": PERIOD, "cycles": self.cycles,
                "end_ps": self.end_ps, "order": files,
                "modules": [self.mods[mn] for mn in files],
                "features": sorted(self.features)}


def clean_ir(case):
    """Drop generator scratch keys (tuples) so case.json round-trips."""
    for m in case["modules"]:
        for s in m["ports"]:
            s.pop("conn", None)
    return case


def vector_feedback(case):
    """Names of modules below the top that drive bits of an inout vector
    port from other bits of the same port through zero-delay logic in the
    module (a Verilog module under a VHDL parent, or a VHDL module under a
    Verilog module under VHDL).  nvc 0.26.0 never leaves the time step on that
    (fuzz-mixed repro vec-inout-bit-feedback-deltaloop); cases get the
    feature "vecfb" and an outcome difference of theirs the hint "vecfb"
    (tools/fuzz-known-M1.txt counts it apart)."""
    out = []
    for m in case["modules"]:
        if m["top"] or m["kind"] == "short":
            continue
        vec = {p["name"] for p in m["ports"]
               if p["dir"] == "inout" and p["w"] > 1}
        if not vec:
            continue
        deps = {}
        for it in m["items"]:
            if it["k"] in ("ff", "ptri"):
                continue
            reads = {lf["sig"] for f in ("d", "en") for lf in
                     _leaves(it.get(f))}
            deps.setdefault(it["t"]["sig"], set()).update(reads)
        for p in vec:
            seen, todo = set(), list(deps.get(p, ()))
            while todo:
                x = todo.pop()
                if x not in seen:
                    seen.add(x)
                    todo += deps.get(x, ())
            if p in seen:
                out.append(m["name"])
                break
    return out


def generate(seed, profile=None):
    case = clean_ir(Gen(seed).generate())
    if vector_feedback(case):
        case["features"] = sorted(set(case["features"]) | {"vecfb"})
    return case


# =============================================================== check

def _leaves(e):
    if e is None:
        return
    if e["o"] == "ref":
        yield e
    for k in ("a", "b"):
        if k in e:
            yield from _leaves(e[k])


def check(case):
    """Legality of an M1 IR against the rules of the module docstring,
    recomputed from the IR alone: electrical nodes from the port maps,
    then weak polarity, zero-delay loops, port mode direction, clean
    enables and resets, phase (no register reads data of its own edge
    from another module) and stimulus times.  Returns a list of errors."""
    mods = {m["name"]: m for m in case["modules"]}
    parent, uf = {}, {}
    pairs, dconns = [], []

    def find(k):
        while uf.setdefault(k, k) != k:
            uf[k] = uf[uf[k]]
            k = uf[k]
        return k

    def union(a, b):
        uf[find(a)] = find(b)

    def sigs(m):
        return {s["name"]: s for s in m["sigs"] + m["ports"]}

    for m in case["modules"]:
        for inst in m["insts"]:
            parent[inst["mod"]] = m["name"]
            c = mods[inst["mod"]]
            cports = {p["name"]: p for p in c["ports"]}
            for cn in inst["conns"]:
                tag = (c["name"], cn["port"])
                bits = []
                for i in range(cn["hi"] - cn["lo"] + 1):
                    a, b = (m["name"], cn["sig"], cn["lo"] + i), \
                        (c["name"], cn["port"], i)
                    union(a, b)
                    pairs.append((a, b, tag))
                    bits.append((b, a))
                if cports[cn["port"]]["dir"] in ("in", "out"):
                    dconns.append((tag, cports[cn["port"]]["dir"], bits))
        for p in m["ports"]:
            if p.get("alias"):
                for i in range(p["w"]):
                    union((m["name"], p["name"], i),
                          (m["name"], p["alias"], i))
                    pairs.append(((m["name"], p["name"], i),
                                  (m["name"], p["alias"], i), None))

    def nodes_of(mn, ref):
        return [find((mn, ref["sig"], i))
                for i in range(ref["lo"], ref["hi"] + 1)]

    errs = []
    drivers = {}        # node -> [(module, kind, item)]
    dkeys = []          # (driven bit, module)
    weakpol = {}        # node -> set of weak values
    deps = {}           # node -> set of nodes read combinationally
    regdeps = []        # (module, edge, expr list) of edge processes
    for m in case["modules"]:
        mn = m["name"]
        ss = sigs(m)
        for s in m["sigs"]:
            if s.get("net") in ("tri0", "tri1"):
                for i in range(s["w"]):
                    dkeys.append(((mn, s["name"], i), mn))
                    n = find((mn, s["name"], i))
                    weakpol.setdefault(n, set()).add(s["net"][-1])
            if s["kind"] in ("stim", "clk") or s.get("bdrv"):
                for i in range(s["w"]):
                    dkeys.append(((mn, s["name"], i), mn))
                    drivers.setdefault(find((mn, s["name"], i)),
                                       []).append((mn, "stim", s))
        for it in m["items"]:
            k = it["k"]
            if k == "ff":
                q = ss[it["q"]]
                tgt = nodes_of(mn, {"sig": it["q"], "lo": 0,
                                    "hi": q["w"] - 1})
            else:
                tgt = nodes_of(mn, it["t"])
            if m["lang"] == "vhdl" and (k in ("mixs", "bufif") or
                                        (k == "weak" and
                                         it["form"] != "vhdl")):
                errs.append("%s: %s item in a VHDL module" % (mn, k))
            ref = it["t"] if k != "ff" else {"sig": it["q"], "lo": 0,
                                               "hi": ss[it["q"]]["w"] - 1}
            for i in range(ref["lo"], ref["hi"] + 1):
                dkeys.append(((mn, ref["sig"], i), mn))
            for n in tgt:
                drivers.setdefault(n, []).append((mn, k, it))
                if k == "weak":
                    weakpol.setdefault(n, set()).add(it["v"])
                if k == "mixs":
                    weakpol.setdefault(n, set()).add(
                        "0" if it["s0"] != "strong" else "1")
            reads = [x for f in ("d", "en", "rst") for x in
                     _leaves(it.get(f))]
            if k in ("ff", "ptri"):
                regdeps.append((mn, it["edge"], it))
            else:
                for n in tgt:
                    for lf in reads:
                        deps.setdefault(n, set()).update(nodes_of(mn, lf))
    for m in case["modules"]:
        bd = {s["name"]: s for s in m["sigs"] if s.get("bdrv")}
        for _, name, v in m.get("stim", []):
            if name in bd:
                for i, ch in enumerate(reversed(v)):
                    if ch in "HL":
                        weakpol.setdefault(find((m["name"], name, i)),
                                           set()).add("1" if ch == "H"
                                                      else "0")
    for n, pols in weakpol.items():
        if len(pols) > 1:
            errs.append("node %s: weak drivers of both polarities" % (n,))
    # zero-delay loops
    state = {}

    def visit(n, stack):
        st = state.get(n)
        if st == 1:
            errs.append("zero-delay loop through %s" % (n,))
            return
        if st == 2:
            return
        state[n] = 1
        for x in deps.get(n, ()):
            visit(x, stack)
        state[n] = 2
    for n in list(deps):
        visit(n, [])
    # port mode direction
    ok = direction_rule(pairs, dconns)
    for key, mn in dkeys:
        if not ok(key):
            errs.append("%s.%s(%d): driver on the wrong side of an in or "
                        "out port" % key)
    # clean nodes: one driver, clean stimulus or clean logic of clean nodes
    # (greatest fixpoint: a register that reads itself starts at 0)
    clean = {n for n, ds in drivers.items() if len(ds) == 1 and
             (ds[0][1] in ("ff", "stim") or
              (ds[0][1] == "tri" and ds[0][2]["en"] is None))}
    changed = True
    while changed:
        changed = False
        for n in sorted(clean):
            dm, kind, it = drivers[n][0]
            if kind == "stim":
                ok = it["kind"] in ("stim", "clk")
            else:
                ok = all(set(nodes_of(dm, lf)) <= clean
                         for f in ("d", "rst")
                         for lf in _leaves(it.get(f)))
                ok = ok and not any(c in "XZ" for c in _consts(it.get("d")))
            if not ok:
                clean.discard(n)
                changed = True
    for m in case["modules"]:
        for it in m["items"]:
            for f in ("en", "rst"):
                for lf in _leaves(it.get(f)):
                    if not set(nodes_of(m["name"], lf)) <= clean:
                        errs.append("%s: %s of a %s item is not clean" % (
                            m["name"], f, it["k"]))
            if it["k"] == "mixs" or (it["k"] == "weak"):
                for lf in _leaves(it.get("d")):
                    if not set(nodes_of(m["name"], lf)) <= clean:
                        errs.append("%s: data of a %s item is not clean" %
                                    (m["name"], it["k"]))
    # phase: registers of edge E read nothing that a register of edge E in
    # another module changes (through any zero-delay path)
    memo = {}

    def regs_behind(n):
        if n in memo:
            return memo[n]
        memo[n] = set()
        out = set()
        for dm, kind, it in drivers.get(n, ()):
            if kind == "ff":
                out.add((it["edge"], dm))
            if kind == "ptri":
                out.add((it["edge"], dm))
        for x in deps.get(n, ()):
            out |= regs_behind(x)
        memo[n] = out
        return out
    for mn, edge, it in regdeps:
        for f in ("d", "en", "rst"):
            for lf in _leaves(it.get(f)):
                for n in nodes_of(mn, lf):
                    for e2, m2 in regs_behind(n):
                        if e2 == edge and m2 != mn:
                            errs.append("%s: %s-edge register reads %s of "
                                        "%s" % (mn, edge, lf["sig"], m2))
    top = mods[case["top"]]
    for t, n, v in top.get("stim", ()):
        if t % PERIOD not in STIM_OFFS:
            errs.append("stimulus of %s at %d ps is on a clock edge" %
                        (n, t))
    return sorted(set(errs))


def _consts(e):
    if e is None:
        return ""
    if e["o"] == "c":
        return e["v"]
    return "".join(_consts(e[k]) for k in ("a", "b") if k in e)


# ================================================================ emit

def _rng(lo, hi, w, vhdl):
    if vhdl:
        return "(%d)" % lo if lo == hi else "(%d downto %d)" % (hi, lo)
    return "[%d]" % lo if lo == hi else "[%d:%d]" % (hi, lo)


def _sref(sigw, name, lo, hi, vhdl):
    """Reference to bits lo..hi of a signal of width sigw."""
    if sigw == 1:
        return name
    if lo == 0 and hi == sigw - 1:
        return name
    return name + _rng(lo, hi, sigw, vhdl)


class Emitter:
    def __init__(self, case, m, lang, oracle=False):
        self.case = case
        self.m = m
        self.lang = lang          # language this module is printed in
        self.mods = {x["name"]: x for x in case["modules"]}
        self.sigs = {s["name"]: s for s in m["sigs"] + m["ports"]}
        self.clean = {}
        self.oracle = oracle
        self.split = self.split_ports(m)

    def split_ports(self, m):
        """Oracle: a vector port is printed as one scalar port per bit
        (p__0, p__1, ...): nvc loses the weak strength of a net across a
        vector port (fuzz-mixed repro vec-port-strength), scalar ports keep
        it."""
        if not self.oracle or m["kind"] == "short":
            return set()
        return {p["name"] for p in m["ports"] if p["w"] > 1}

    def sref(self, name, lo, hi):
        if name in self.split:
            bits = ["%s__%d" % (name, i) for i in range(hi, lo - 1, -1)]
            return bits[0] if len(bits) == 1 else "{%s}" % ", ".join(bits)
        return _sref(self.w(name), name, lo, hi, False)

    def w(self, name):
        return self.sigs[name]["w"]

    def dirty(self, name):
        s = self.sigs[name]
        if s["kind"] in ("stim", "reg", "cmb", "clk"):
            return not s.get("clean")
        if s["kind"] == "out":
            return not s.get("clean")
        if s["kind"] == "port" and s["dir"] == "in":
            return not s.get("clean")
        return True

    # ------------------------------------------------------------ VHDL

    def vconst(self, v):
        return "'%s'" % v if len(v) == 1 else '"%s"' % v

    def vexpr(self, e):
        o = e["o"]
        if o == "c":
            return self.vconst(e["v"])
        if o == "ref":
            r = _sref(self.w(e["sig"]), e["sig"], e["lo"], e["hi"], True)
            return "to_x01z(%s)" % r if self.dirty(e["sig"]) else r
        if o == "not":
            return "(not %s)" % self.vexpr(e["a"])
        return "(%s %s %s)" % (self.vexpr(e["a"]), o, self.vexpr(e["b"]))

    def vcond(self, e):
        """Condition of a clean bit expression; a constant is a boolean
        ('1' = '1' is ambiguous between the character types)"""
        if e["o"] == "c":
            return "true" if e["v"] == "1" else "false"
        return "%s = '1'" % self.vexpr(e)

    def vtarget(self, t):
        return _sref(self.w(t["sig"]), t["sig"], t["lo"], t["hi"], True)

    def vtype(self, w):
        return "std_logic" if w == 1 else \
            "std_logic_vector(%d downto 0)" % (w - 1)

    def vdefault(self, w, ch):
        return "'%s'" % ch if w == 1 else "(others => '%s')" % ch

    def vhdl_item(self, it, out, k):
        kind = it["k"]
        if kind == "tri":
            t = self.vtarget(it["t"])
            d = self.vexpr(it["d"])
            if it["en"] is None:
                out.append("  %s <= %s;" % (t, d))
            else:
                w = it["t"]["hi"] - it["t"]["lo"] + 1
                out.append("  %s <= %s when %s else %s;" % (
                    t, d, self.vcond(it["en"]), self.vconst("Z" * w)))
        elif kind == "weak":
            assert it["form"] == "vhdl"
            t = self.vtarget(it["t"])
            ch = "H" if it["v"] == "1" else "L"
            if it["en"] is None:
                out.append("  %s <= '%s';" % (t, ch))
            else:
                out.append("  %s <= '%s' when %s else 'Z';" % (
                    t, ch, self.vcond(it["en"])))
        elif kind in ("ff", "ptri"):
            fn = "rising_edge" if it["edge"] == "pos" else "falling_edge"
            out.append("  fz_p%d: process (clk) is" % k)
            out.append("  begin")
            out.append("    if %s(clk) then" % fn)
            if kind == "ff":
                q = it["q"]
                if it["rst"] is not None:
                    out.append("      if %s then" % self.vcond(it["rst"]))
                    out.append("        %s <= %s;" % (q, self.vconst(
                        it["rv"])))
                    out.append("      else")
                    out.append("        %s <= %s;" % (q, self.vexpr(
                        it["d"])))
                    out.append("      end if;")
                else:
                    out.append("      %s <= %s;" % (q, self.vexpr(it["d"])))
            else:
                t = self.vtarget(it["t"])
                w = it["t"]["hi"] - it["t"]["lo"] + 1
                out.append("      if %s then" % self.vcond(it["en"]))
                out.append("        %s <= %s;" % (t, self.vexpr(it["d"])))
                out.append("      else")
                out.append("        %s <= %s;" % (t, self.vconst("Z" * w)))
                out.append("      end if;")
            out.append("    end if;")
            out.append("  end process;")
        else:
            raise ValueError("item %s has no VHDL form" % kind)

    def vport(self, p):
        if p["dir"] == "in":
            return "%s : in %s" % (p["name"], self.vtype(p["w"]))
        ch = "Z"
        if p["dir"] == "out" and p.get("plan", {}).get("how") == "port":
            ch = "0"
        return "%s : %s %s := %s" % (p["name"], p["dir"], self.vtype(p["w"]),
                                     self.vdefault(p["w"], ch))

    def vcomp_port(self, p):
        return "%s : %s %s" % (p["name"], p["dir"], self.vtype(p["w"]))

    def emit_vhdl(self):
        m = self.m
        o = ["library ieee;", "use ieee.std_logic_1164.all;",
             "use std.textio.all;", "", "entity %s is" % m["name"]]
        if m["ports"]:
            o.append("  port (")
            o.append(";\n".join("    " + self.vport(p) for p in m["ports"]))
            o.append("  );")
        o.append("end entity;")
        o.append("")
        o.append("architecture fz of %s is" % m["name"])
        for inst in m["insts"]:
            c = self.mods[inst["mod"]]
            if not inst["entity"]:
                o.append("  component %s is" % c["name"])
                o.append("    port (")
                o.append(";\n".join("      " + self.vcomp_port(p)
                                    for p in c["ports"]))
                o.append("    );")
                o.append("  end component;")
        for s in m["sigs"]:
            k = s["kind"]
            if k in ("bus", "out"):
                init = " := %s" % self.vdefault(s["w"], "Z")
            elif k in ("reg", "clk"):
                init = " := %s" % self.vdefault(s["w"], "0")
            elif k == "stim":
                init = " := %s" % self.vdefault(s["w"], s.get("init", "0"))
            else:
                init = ""
            o.append("  signal %s : %s%s;" % (s["name"], self.vtype(s["w"]),
                                              init))
        o.append("begin")
        for k, it in enumerate(m["items"]):
            self.vhdl_item(it, o, k)
        for inst in m["insts"]:
            c = self.mods[inst["mod"]]
            what = ("entity work.%s" % c["name"]) if inst["entity"] \
                else c["name"]
            o.append("  %s: %s" % (inst["label"], what))
            o.append("    port map (")
            cs = []
            for cn in inst["conns"]:
                a = self.sigs[cn["sig"]]
                act = cn["sig"] if cn["whole"] else \
                    a["name"] + _rng(cn["lo"], cn["hi"], a["w"], True)
                cs.append("      %s => %s" % (cn["port"], act))
            o.append(",\n".join(cs))
            o.append("    );")
        if m["top"]:
            self.vhdl_stim(o)
        self.vhdl_sampler(o)
        o.append("end architecture;")
        return "\n".join(o) + "\n"

    def vhdl_stim(self, o):
        m = self.m
        o.append("  fz_clk: process is")
        o.append("  begin")
        o.append("    loop")
        o.append("      wait for %d ps; clk <= '1';" % HALF)
        o.append("      wait for %d ps; clk <= '0';" % HALF)
        o.append("    end loop;")
        o.append("  end process;")
        o.append("  fz_stim: process is")
        o.append("    variable l : line;")
        o.append("  begin")
        now = 0
        for t, n, v in m["stim"]:
            if t > now:
                o.append("    wait for %d ps;" % (t - now))
                now = t
            o.append("    %s <= %s;" % (n, self.vconst(v)))
        o.append("    wait for %d ps;" % (self.case["end_ps"] - now))
        o.append("    write(l, string'(\"FZ END\"));")
        o.append("    writeline(output, l);")
        o.append("    std.env.finish;")
        o.append("    wait;")
        o.append("  end process;")

    def vhdl_sampler(self, o):
        m = self.m
        if not m["probes"]:
            return
        o.append("  fz_sample: process is")
        o.append("    variable l : line;")
        o.append("  begin")
        o.append("    wait for %d ps;" % SAMPLE_OFF)
        o.append("    loop")
        o.append("      write(l, string'(\"FZS \") & integer'image(now / 1 ps)"
                 " & string'(\" %s\"));" % m["name"])
        for p in m["probes"]:
            r = _sref(self.w(p["sig"]), p["sig"], p["bit"], p["bit"], True)
            o.append("      write(l, string'(' ' & std_logic'image(%s)(2)));"
                     % r)
        o.append("      writeline(output, l);")
        o.append("      wait for 1 ns;")
        o.append("    end loop;")
        o.append("  end process;")

    # ---------------------------------------------------- SystemVerilog

    def sconst(self, v):
        return "%d'b%s" % (len(v), v.lower())

    def sz(self, w):
        return "{%d{1'bz}}" % w if w > 1 else "1'bz"

    def sexpr(self, e):
        o = e["o"]
        if o == "c":
            return self.sconst(e["v"])
        if o == "ref":
            return self.sref(e["sig"], e["lo"], e["hi"])
        if o == "not":
            return "(~%s)" % self.sexpr(e["a"])
        op = {"and": "&", "or": "|", "xor": "^"}[o]
        return "(%s %s %s)" % (self.sexpr(e["a"]), op, self.sexpr(e["b"]))

    def starget(self, t):
        return self.sref(t["sig"], t["lo"], t["hi"])

    def svec(self, w):
        return "" if w == 1 else "[%d:0] " % (w - 1)

    def sv_item(self, it, out, decl, k):
        kind = it["k"]
        if kind == "tri":
            t = self.starget(it["t"])
            w = it["t"]["hi"] - it["t"]["lo"] + 1
            if it["en"] is None:
                out.append("  assign %s = %s;" % (t, self.sexpr(it["d"])))
            else:
                out.append("  assign %s = %s ? %s : %s;" % (
                    t, self.sexpr(it["en"]), self.sexpr(it["d"]),
                    self.sz(w)))
        elif kind == "weak":
            t = self.starget(it["t"])
            form = it["form"]
            if form == "prim":
                out.append("  %s (%s);" % (
                    "pullup" if it["v"] == "1" else "pulldown", t))
                return
            st = "pull" if form == "passign" else "weak"
            v = "1'b%s" % it["v"]
            rhs = v if it["en"] is None else "%s ? %s : 1'bz" % (
                self.sexpr(it["en"]), v)
            out.append("  assign (%s1, %s0) %s = %s;" % (st, st, t, rhs))
        elif kind == "mixs":
            t = self.starget(it["t"])
            out.append("  assign (%s1, %s0) %s = %s ? %s : 1'bz;" % (
                it["s1"], it["s0"], t, self.sexpr(it["en"]),
                self.sexpr(it["d"])))
        elif kind == "bufif":
            t = self.starget(it["t"])
            out.append("  %s (%s, %s, %s);" % (
                "bufif0" if it["inv"] else "bufif1", t, self.sexpr(it["d"]),
                self.sexpr(it["en"]) if not it["inv"] else
                "~(%s)" % self.sexpr(it["en"])))
        elif kind == "ff":
            ev = "posedge" if it["edge"] == "pos" else "negedge"
            q = it["q"]
            if it.get("port") and self.lang == "sv" and \
                    self.m["lang"] == "vhdl":
                # VHDL out port written by a process: an internal
                # register drives the port (VHDL ports are not variables)
                w = self.w(q)
                decl.append("  logic %sfz_q%d = %s;" % (
                    self.svec(w), k, self.sconst("0" * w)))
                out.append("  assign %s = fz_q%d;" % (
                    self.sref(q, 0, w - 1), k))
                q = "fz_q%d" % k
            elif q in self.split:
                q = self.sref(q, 0, self.w(q) - 1)
            if it["rst"] is not None:
                out.append("  always @(%s clk) if ($time != 0) if (%s) "
                           "%s <= %s; else %s <= %s;" % (
                               ev, self.sexpr(it["rst"]), q,
                               self.sconst(it["rv"]), q,
                               self.sexpr(it["d"])))
            else:
                out.append("  always @(%s clk) if ($time != 0) %s <= %s;" % (
                    ev, q, self.sexpr(it["d"])))
        elif kind == "ptri":
            ev = "posedge" if it["edge"] == "pos" else "negedge"
            w = it["t"]["hi"] - it["t"]["lo"] + 1
            decl.append("  logic %sfz_t%d = %s;" % (self.svec(w), k,
                                                  self.sz(w)))
            out.append("  always @(%s clk) if ($time != 0) "
                       "fz_t%d <= %s ? %s : %s;" % (
                ev, k, self.sexpr(it["en"]), self.sexpr(it["d"]),
                self.sz(w)))
            out.append("  assign %s = fz_t%d;" % (self.starget(it["t"]), k))
        else:
            raise ValueError(kind)

    def sport(self, p):
        if p["name"] in self.split:
            one = dict(p, w=1)
            return ",\n  ".join(self.sport(dict(one, name="%s__%d" % (
                p["name"], i))) for i in range(p["w"]))
        native = self.m["lang"] == "sv"
        if p["dir"] == "in":
            k = p.get("vkind", "wire") if native else "wire"
            return "input %s %s%s" % (k, self.svec(p["w"]), p["name"])
        if p["dir"] == "out":
            if native and p.get("vkind") == "logic":
                init = ""
                if p.get("vinit"):
                    init = " = %s" % self.sconst("0" * p["w"])
                return "output logic %s%s%s" % (self.svec(p["w"]), p["name"],
                                                init)
            return "output wire %s%s" % (self.svec(p["w"]), p["name"])
        return "inout wire %s%s" % (self.svec(p["w"]), p["name"])

    def emit_sv(self):
        m = self.m
        o = ["`timescale 1ps/1ps", ""]
        decl = []
        if m["kind"] == "short":
            w = m["sigs"][0]["w"]
            o.append("module %s(.pa(w), .pb(w));" % m["name"])
            o.append("  inout %sw;" % self.svec(w))
            o.append("  wire %sw;" % self.svec(w))
        else:
            if m["ports"]:
                o.append("module %s(" % m["name"])
                o.append(",\n".join("  " + self.sport(p) for p in m["ports"]))
                o.append(");")
            else:
                o.append("module %s;" % m["name"])
            for s in m["sigs"]:
                k = s["kind"]
                if k in ("bus", "out"):
                    net = s.get("net", "wire") if self.m["lang"] == "sv" \
                        else "wire"
                    o.append("  %s %s%s;" % (net, self.svec(s["w"]),
                                             s["name"]))
                elif k in ("reg", "clk"):
                    o.append("  logic %s%s = %s;" % (
                        self.svec(s["w"]), s["name"],
                        self.sconst("0" * s["w"])))
                elif k == "stim":
                    o.append("  logic %s%s = %s;" % (
                        self.svec(s["w"]), s["name"],
                        self.sconst(s.get("init", "0") * s["w"])))
                else:
                    o.append("  wire %s%s;" % (self.svec(s["w"]), s["name"]))
            if self.m["lang"] == "vhdl":
                # nets that a VHDL tri0/tri1 cannot have; VHDL 'H'/'L'
                # drivers are weak (to_verilog)
                pass
            for p in m["ports"]:
                if p.get("plan", {}).get("how") == "port" and \
                        self.m["lang"] == "sv" and p.get("vkind") == "logic" \
                        and not p.get("vinit"):
                    o.append("  initial %s = %s;" % (
                        self.sref(p["name"], 0, p["w"] - 1),
                        self.sconst("0" * p["w"])))
        body = []
        for k, it in enumerate(m["items"]):
            it2 = it
            if it["k"] == "weak" and it["form"] == "vhdl":
                # VHDL 'H' / 'L' is a weak driver (to_verilog)
                it2 = dict(it, form="wassign")
            self.sv_item(it2, body, decl, k)
        o += decl + body
        for inst in m["insts"]:
            c = self.mods[inst["mod"]]
            cs = []
            csplit = Emitter(self.case, c, "sv", self.oracle).split
            for cn in inst["conns"]:
                if cn["port"] in csplit:
                    for i in range(cn["hi"] - cn["lo"] + 1):
                        cs.append(".%s__%d(%s)" % (cn["port"], i, self.sref(
                            cn["sig"], cn["lo"] + i, cn["lo"] + i)))
                    continue
                a = self.sigs[cn["sig"]]
                act = self.sref(cn["sig"], 0, a["w"] - 1) if cn["whole"] \
                    else self.sref(cn["sig"], cn["lo"], cn["hi"])
                cs.append(".%s(%s)" % (cn["port"], act))
            o.append("  %s %s(%s);" % (c["name"], inst["label"],
                                       ", ".join(cs)))
        if m["top"]:
            self.sv_stim(o)
        self.sv_sampler(o)
        o.append("endmodule")
        return "\n".join(o) + "\n"

    def sv_stim(self, o):
        m = self.m
        o.append("  always #%d clk = ~clk;" % HALF)
        bd = [s for s in m["sigs"] if s["kind"] == "bus" and s.get("bdrv")]
        for s in bd:
            w = s["w"]
            o.append("  logic %sfz_%s_s = %s;" % (self.svec(w), s["name"],
                                                  self.sz(w)))
            o.append("  logic %sfz_%s_w = %s;" % (self.svec(w), s["name"],
                                                  self.sz(w)))
            o.append("  assign %s = fz_%s_s;" % (s["name"], s["name"]))
            o.append("  assign (weak1, weak0) %s = fz_%s_w;" % (s["name"],
                                                              s["name"]))
        bdn = {s["name"] for s in bd}
        o.append("  initial begin")
        now = 0
        for t, n, v in m["stim"]:
            if t > now:
                o.append("    #%d;" % (t - now))
                now = t
            if n in bdn:
                strong = "".join({"H": "z", "L": "z"}.get(c, c.lower())
                                 for c in v)
                weak = "".join({"H": "1", "L": "0"}.get(c, "z") for c in v)
                o.append("    fz_%s_s = %d'b%s; fz_%s_w = %d'b%s;" % (
                    n, len(v), strong, n, len(v), weak))
            else:
                o.append("    %s = %s;" % (n, self.sconst(v)))
        o.append("    #%d;" % (self.case["end_ps"] - now))
        o.append('    $display("FZ END");')
        o.append("    $finish;")
        o.append("  end")

    def sv_sampler(self, o):
        m = self.m
        if not m["probes"]:
            return
        refs = [self.sref(p["sig"], p["bit"], p["bit"]) for p in m["probes"]]
        fmt = "FZS %%0d %s%s" % (m["name"], " %v" * len(refs))
        o.append("  initial begin")
        o.append("    #%d;" % SAMPLE_OFF)
        o.append("    forever begin")
        o.append('      $display("%s", $time, %s);' % (fmt, ", ".join(refs)))
        o.append("      #1000;")
        o.append("    end")
        o.append("  end")


def render(case):
    """{file name: text}: the mixed design and the SystemVerilog oracle."""
    files = {}
    for m in case["modules"]:
        if m["lang"] == "vhdl":
            files[m["name"] + ".vhd"] = Emitter(case, m, "vhdl").emit_vhdl()
        else:
            files[m["name"] + ".sv"] = Emitter(case, m, "sv").emit_sv()
        files["or_" + m["name"] + ".sv"] = Emitter(case, m, "sv",
                                                   True).emit_sv()
    return files


def mixed_files(case):
    return [m["name"] + (".vhd" if m["lang"] == "vhdl" else ".sv")
            for m in case["modules"]]


def oracle_files(case):
    return ["or_" + m["name"] + ".sv" for m in case["modules"]]


def probe_table(case):
    """[(module, [(signal, bit, role, lang), ...])] in sampler order."""
    return [(m["name"], [(p["sig"], p["bit"], p["role"], m["lang"])
                         for p in m["probes"]]) for m in case["modules"]]


def run_block(case):
    return {"lang": "mixed", "std": "2008", "tier": TIER,
            "files": mixed_files(case), "oracle_files": oracle_files(case),
            "top": case["top"], "top_lang": case["top_lang"],
            "end_marker": "FZ END",
            "stop_time_ns": (case["end_ps"] + PERIOD) // 1000,
            "end_ps": case["end_ps"],
            "probes": probe_table(case),
            "features": case.get("features", []),
            "observe": {"vcd": False}}


def write_case(case, dest):
    os.makedirs(dest, exist_ok=True)
    for n, text in render(case).items():
        with open(os.path.join(dest, n), "w") as f:
            f.write(text)
    with open(os.path.join(dest, "case.json"), "w") as f:
        json.dump({"format": FORMAT, "run": run_block(case), "ir": case}, f,
                  indent=1, sort_keys=True)
    return dest


def load_ir(dest):
    with open(os.path.join(dest, "case.json")) as f:
        return json.load(f)["ir"]
