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

"""Tiers S1D, S1E and S1C: SDF back-annotation of the netlists of S1P/S1Q.

The netlist of a case is a tier S1P or S1Q netlist (gen_nl) whose cells have
module paths (and, in S1C, timing checks) with default limits.  This module
adds three side files to the case directory (casefile.render):

  sdf.sdf        the SDF file (IEEE 1497) that annotates the cell instances
  baked.sv       the same design with the SDF values written into per-instance
                 copies of the cell modules as `specify` literals (the
                 "baked" oracle: nvc with the SDF equals nvc without it on
                 this file); a net delay is an inserted one-path buffer cell
  records.gold   the annotation records the matcher must produce
                 (`nvc -e --sdf=... --dump-sdf-records`), instance blocks in
                 any order

Tiers:
  S1D  IOPATH (edges, bit selects, COND/CONDELSE, 1/2/3/6/12 delay values,
       min:typ:max with missing members, empty values), ABSOLUTE and
       INCREMENT, PATHPULSE and PATHPULSEPERCENT, instance paths with either
       divider and wildcard cells
  S1E  S1D without pulses, plus PORT, INTERCONNECT, NETDELAY and DEVICE
  S1C  SETUP, HOLD, SETUPHOLD, RECOVERY, REMOVAL, RECREM, WIDTH, PERIOD and
       SKEW limits of the cells' timing checks, negative limits of
       $setuphold with delayed signals

Everything here is written from IEEE 1800-2017 clause 30, 31 and 32 and
IEEE 1497, independent of the matcher it tests.  Values are picoseconds;
the generator keeps every delay a multiple of 50 ps (the grid of S1P, so
that the same-step ties of gen_nl stay away), the negative limits of
$setuphold are 7 ps off the grid for the same reason.
"""

import os
import re

from . import prng

TIERS = ("S1D", "S1E", "S1C")


def icarus_profile():
    """HDLFUZZ_SDF_PROFILE=icarus: only what Icarus Verilog applies from an
    SDF file (the comparison harness of the lane keeps the list): IOPATH
    ABSOLUTE with whole delay values, COND, edges posedge/negedge, scalar
    outputs, INTERCONNECT; no INCREMENT, CONDELSE, wildcard instances,
    pulses, DEVICE, PORT, NETDELAY, empty or missing values, and at most 2
    delay values (with 3 or more the specify literal and the SDF value of
    Icarus differ in the transitions to and from x and z)"""
    return os.environ.get("HDLFUZZ_SDF_PROFILE") == "icarus"

# cells that a glitching signal drives (an asynchronous reset or a clock that
# pulses at zero width): a zero delay on their paths or nets makes the result
# depend on the order of the events of the glitch (IEEE 1800 4.7), so no
# zero delays there
GLITCH_CELLS = ("fz_dffap", "fz_dffgp", "fz_glt_p")

GRID = (50, 100, 150, 200, 250, 300, 400, 500)
# order of 1800-2017 Table 30-2
T01, T10, T0Z, TZ1, T1Z, TZ0, T0X, TX1, T1X, TX0, TXZ, TZX = range(12)
SEL = {"min": 0, "typ": 1, "max": 2}


# --------------------------------------------------------------- tables

def expand(vals):
    """Table 30-2 and 30-3: the 12 transition delays of 1, 2, 3, 6 or 12
    values (None = not given).  Returns a list of 12 values, None where the
    input does not determine one (then the old value stays)."""
    n = len(vals)
    if n == 12:
        return list(vals)
    m = {1: (0, 0, 0, 0, 0, 0), 2: (0, 1, 0, 0, 1, 1),
         3: (0, 1, 2, 0, 2, 1), 6: (0, 1, 2, 3, 4, 5)}[n]
    out = [vals[m[i]] for i in range(6)] + [None] * 6

    def both(a, b):
        return out[a] is not None and out[b] is not None

    if both(T0Z, T01):
        out[T0X] = min(out[T0Z], out[T01])
    if both(T1Z, T10):
        out[T1X] = min(out[T1Z], out[T10])
    if both(TZ1, TZ0):
        out[TZX] = min(out[TZ1], out[TZ0])
    if both(TZ0, T10):
        out[TX0] = max(out[TZ0], out[T10])
    if both(TZ1, T01):
        out[TX1] = max(out[TZ1], out[T01])
    if both(T1Z, T0Z):
        out[TXZ] = max(out[T1Z], out[T0Z])
    return out


def ns(ps):
    """A delay in ps as the literal of a 1ns/1ps module"""
    s = "%.3f" % (ps / 1000.0)
    s = s.rstrip("0").rstrip(".")
    return s if s else "0"


def short(v12):
    """The shortest delay list of 1, 2, 3, 6 or 12 values that expands to v12"""
    if len(v12) == 12:
        for n, pick in ((1, (T01,)), (2, (T01, T10)), (3, (T01, T10, T0Z)),
                        (6, tuple(range(6)))):
            lst = [v12[i] for i in pick]
            if expand(lst) == list(v12):
                return lst
    return list(v12)


def lit(vals):
    """A specify delay list of 1, 2, 3, 6 or 12 values"""
    vals = short(vals)
    return "(" + ", ".join(ns(v) for v in vals) + ")" if len(vals) > 1 \
        else ns(vals[0])


# ---------------------------------------------------------------- cells

class P:
    """A module path of a cell: n-th in the specify block"""
    def __init__(self, src, dst, dbit, cond, edge, vals, conn="par",
                 dsrc=None):
        self.src, self.dst, self.dbit = src, dst, dbit
        self.cond, self.edge, self.vals = cond, edge, vals
        self.conn, self.dsrc = conn, dsrc


class C:
    """A timing check of a cell.  kind: setup hold setuphold recovery
    removal recrem skew width period; ev: the (edge, port) events in the
    order of the system task; limits: default limits in ps"""
    def __init__(self, kind, ev, limits, ntf, extra=""):
        self.kind, self.ev, self.limits = kind, ev, limits
        self.ntf, self.extra = ntf, extra


class Cell:
    def __init__(self, name, width_out, head, body, paths, checks=(),
                 nv=0, delayed=False):
        self.name = name
        self.out_w = width_out      # bits of the output port o/q
        self.head = head            # module header after the name
        self.body = body            # text between header and specify
        self.paths = list(paths)
        self.checks = list(checks)
        self.nv = nv                # width of the violation port v
        self.delayed = delayed


LUT2 = """  reg [3:0] init_r = init;
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    if ((i0 ^ i1) === 1'b0 || (i0 ^ i1) === 1'b1)
      o_r = init_r[{i1, i0}];
    else
      o_r = 1'bx;
"""

LUTD = """  reg [3:0] init_r = init;
  reg [3:0] init2_r = init2;
  reg [1:0] o_r;
  assign o = o_r;
  always @(i0 or i1 or i2)
    if ((i0 ^ i1 ^ i2) === 1'b0 || (i0 ^ i1 ^ i2) === 1'b1)
      o_r = {init2_r[{i2, i1}], init_r[{i1, i0}]};
    else
      o_r = 2'bxx;
"""

LUT4 = """  reg [15:0] init_r = init;
  reg o_r;
  assign o = o_r;
  always @(i0 or i1 or i2 or i3)
    if ((i0 ^ i1 ^ i2 ^ i3) === 1'b0 || (i0 ^ i1 ^ i2 ^ i3) === 1'b1)
      o_r = init_r[{i3, i2, i1, i0}];
    else
      o_r = 1'bx;
"""

DFF = """  reg q_r;
%s  tri0 gsr = fz_gsr.GSR;
  assign #0.05 q = q_r;
  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;
  always @(posedge %s)
    if (r && (r !== 1'bz))
      q_r <= 1'b0;
    else if (ce || (ce === 1'bz))
      q_r <= %s;
"""

DFFA = """  // 70 ps, not 50: a tie with an ar glitch is a race (see gen_nl.py)
  reg q_r;
  tri0 gsr = fz_gsr.GSR;
  assign #0.07 q = q_r;
  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;
  always @(posedge c or posedge ar)
    if (ar && (ar !== 1'bz))
      q_r <= 1'b0;
    else if (ce || (ce === 1'bz))
      q_r <= d;
"""

GLT = """  wire nx = ~x;
  wire nnx = ~nx;
  assign g_pulse = x & nx;
  assign g_dbl = (x & nx) | nnx;
  assign y = x;
"""

CELLS = {c.name: c for c in (
    Cell("fz_lut2p", 1,
         "#(parameter [3:0] init = 4'h0) (output o, input i0, i1)", LUT2,
         [P("i0", "o", None, "i1", None, [50, 100]),
          P("i0", "o", None, "ifnone", None, [200, 150]),
          P("i1", "o", None, None, None, [100])]),
    Cell("fz_lutdp", 2,
         "#(parameter [3:0] init = 4'h0, parameter [3:0] init2 = 4'h0)\n"
         "  (output [1:0] o, input i0, i1, i2)", LUTD,
         [P("i0", "o", 0, "i2", None, [50, 100]),
          P("i0", "o", 0, "ifnone", None, [200, 150]),
          P("i1", "o", None, None, None, [100, 50], conn="full"),
          P("i2", "o", 1, None, None, [150, 100])]),
    Cell("fz_lut4p", 1,
         "#(parameter [15:0] init = 16'h0000)\n"
         "  (output o, input i0, i1, i2, i3)", LUT4,
         [P("i0", "o", None, None, None, [100, 50]),
          P("i1", "o", None, None, None, [150, 200, 100]),
          P("i2", "o", None, None, None, [150, 200, 100]),
          P("i3", "o", None, "i0 == i1", None, [50]),
          P("i3", "o", None, "ifnone", None, [200])]),
    Cell("fz_dffp", 1,
         "#(parameter [0:0] init = 1'b0) (output q, input c, ce, d, r)",
         DFF % ("", "c", "d"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")]),
    # S1P cells that gen_nl adds for the glitches of the kernel: a flip-flop
    # with an asynchronous reset that has a path of its own, one clocked by
    # a combinational signal, and a combinational cell that glitches
    Cell("fz_dffap", 1,
         "#(parameter [0:0] init = 1'b0) (output q, input c, ce, d, ar)",
         DFFA,
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d"),
          P("ar", "q", None, None, "posedge", [250, 150], dsrc="1'b0")]),
    Cell("fz_dffgp", 1,
         "#(parameter [0:0] init = 1'b0) (output q, input gc, ce, d, r)",
         DFF % ("", "gc", "d"),
         [P("gc", "q", None, None, "posedge", [300, 200], dsrc="d")]),
    Cell("fz_glt_p", 1,
         "(output g_pulse, output g_dbl, output y, input x)", GLT,
         [P("x", "y", None, None, None, [100, 100])]),
    # S1C: flip-flops with timing checks.  The violation port v is the
    # notifier of every check; nothing reads it
    Cell("fz_dffc", 1,
         "#(parameter [0:0] init = 1'b0)\n"
         "  (output q, output [1:0] v, input c, ce, d, r)",
         DFF % ("  reg n0 = 1'b0, n1 = 1'b0;\n  assign v = {n1, n0};\n",
                "c", "d"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")],
         [C("setuphold", (("posedge", "c"), ("", "d")), [200, 100], "n0"),
          C("width", (("negedge", "c"),), [500], "n1")], nv=2),
    Cell("fz_dffk", 1,
         "#(parameter [0:0] init = 1'b0)\n"
         "  (output q, output [3:0] v, input c, ce, d, r)",
         DFF % ("  reg n0 = 1'b0, n1 = 1'b0, n2 = 1'b0, n3 = 1'b0;\n"
                "  assign v = {n3, n2, n1, n0};\n", "c", "d"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")],
         [C("setup", (("", "d"), ("posedge", "c")), [150], "n0"),
          C("hold", (("posedge", "c"), ("", "d")), [100], "n1"),
          C("setuphold", (("posedge", "c"), ("", "d")), [250, 120], "n2"),
          C("period", (("posedge", "c"),), [5000], "n3")], nv=4),
    Cell("fz_dffr", 1,
         "#(parameter [0:0] init = 1'b0)\n"
         "  (output q, output [3:0] v, input c, ce, d, r)",
         DFF % ("  reg n0 = 1'b0, n1 = 1'b0, n2 = 1'b0, n3 = 1'b0;\n"
                "  assign v = {n3, n2, n1, n0};\n", "c", "d"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")],
         [C("recovery", (("negedge", "r"), ("posedge", "c")), [300], "n0"),
          C("removal", (("negedge", "r"), ("posedge", "c")), [200], "n1"),
          C("recrem", (("negedge", "r"), ("posedge", "c")), [400, 250],
            "n2"),
          C("skew", (("posedge", "c"), ("", "d")), [8000], "n3")], nv=4),
    # S1C, timing check kinds on the other edge, a notifier read by the
    # cell (the output goes x on a violation), `&&&` conditions on the data
    # and on the reference event (ce is an input that changes at the clock
    # edges, never together with the data of the check)
    Cell("fz_dffm", 1,
         "#(parameter [0:0] init = 1'b0)\n"
         "  (output q, output [3:0] v, input c, ce, d, r)",
         DFF % ("  reg n0 = 1'b0, n1 = 1'b0, n2 = 1'b0, n3 = 1'b0;\n"
                "  assign v = {n3, n2, n1, n0};\n"
                "  always @(n0) q_r <= 1'bx;\n"
                "  always @(n3) q_r <= 1'bx;\n", "c", "d"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")],
         [C("setuphold", (("negedge", "c"), ("", "d", "ce")), [200, 100],
            "n0"),
          C("width", (("posedge", "c"),), [500], "n1"),
          C("period", (("negedge", "c"),), [5000], "n2"),
          C("setup", (("", "d"), ("posedge", "c", "ce")), [150], "n3")],
         nv=4),
    # every check kind with a zero limit in the netlist, set by the SDF file
    Cell("fz_dffz", 1,
         "#(parameter [0:0] init = 1'b0)\n"
         "  (output q, output [7:0] v, input c, ce, d, r)",
         DFF % ("  reg n0 = 1'b0, n1 = 1'b0, n2 = 1'b0, n3 = 1'b0, "
                "n4 = 1'b0, n5 = 1'b0, n6 = 1'b0, n7 = 1'b0;\n"
                "  assign v = {n7, n6, n5, n4, n3, n2, n1, n0};\n",
                "c", "d"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")],
         [C("setup", (("", "d"), ("posedge", "c")), [0], "n0"),
          C("hold", (("posedge", "c"), ("", "d")), [0], "n1"),
          C("setuphold", (("posedge", "c"), ("", "d")), [0, 0], "n2"),
          C("recovery", (("negedge", "r"), ("posedge", "c")), [0], "n3"),
          C("removal", (("negedge", "r"), ("posedge", "c")), [0], "n4"),
          C("recrem", (("negedge", "r"), ("posedge", "c")), [0, 0], "n5"),
          C("width", (("negedge", "c"),), [0], "n6"),
          C("period", (("posedge", "c"),), [0], "n7")], nv=8),
    # delayed reference and data signals: a negative limit delays them
    Cell("fz_dffn", 1,
         "#(parameter [0:0] init = 1'b0)\n"
         "  (output q, output [0:0] v, input c, ce, d, r)",
         DFF % ("  wire dc, dd;\n  reg n0 = 1'b0;\n  assign v = n0;\n",
                "dc", "dd"),
         [P("c", "q", None, None, "posedge", [300, 200], dsrc="d")],
         [C("setuphold", (("posedge", "c"), ("", "d")), [200, 100], "n0",
            extra=", , , dc, dd")], nv=1, delayed=True),
)}

PATH_CELLS = ("fz_lut2p", "fz_lutdp", "fz_lut4p", "fz_dffp", "fz_dffap",
              "fz_dffgp", "fz_glt_p")
CHECK_CELLS = ("fz_dffc", "fz_dffk", "fz_dffr", "fz_dffn", "fz_dffm",
               "fz_dffz")


def path_text(p, vals):
    """One path line.  vals: None for the default delays, a delay list, or
    {bit: delay list} for one parallel path per bit of a vector output."""
    pre = ""
    if p.cond == "ifnone":
        pre = "ifnone "
    elif p.cond:
        pre = "if (%s) " % p.cond

    def one(dst, dl):
        d = lit(dl)
        if p.edge:
            return "%s(%s %s => (%s : %s)) = %s;" % (
                pre, p.edge, p.src, dst, p.dsrc, d)
        return "%s(%s => %s) = %s;" % (pre, p.src, dst, d)

    if isinstance(vals, dict):
        if len(vals) == 1 and None in vals:
            return one(p.dst, vals[None])
        return "\n    ".join(
            one("%s[%d]" % (p.dst, b), vals[b]) for b in sorted(vals))
    dst = p.dst if p.dbit is None else "%s[%d]" % (p.dst, p.dbit)
    dl = p.vals if vals is None else vals
    if p.conn == "full":
        return "%s(%s *> %s) = %s;" % (pre, p.src, dst, lit(dl))
    return one(dst, dl)


def check_text(c, limits):
    def ev(e):
        t = ("%s %s" % (e[0], e[1])).strip()
        return t + (" &&& %s" % e[2] if len(e) > 2 else "")
    a = ", ".join(ev(e) for e in c.ev)
    if c.kind in ("setuphold", "recrem"):
        lim = "%s, %s" % (ns(limits[0]), ns(limits[1]))
    elif c.kind == "width":
        lim = "%s, 0" % ns(limits[0])
    else:
        lim = ns(limits[0])
    return "$%s(%s, %s, %s%s);" % (c.kind, a, lim, c.ntf, c.extra)


def module_text(cell, name, paths=None, pulses=None, limits=None):
    """The text of a cell module.  paths: {index: list or {bit: list}}
    overriding the default delays; pulses: {(src, dst): (reject, error)};
    limits: {check index: [limits]}."""
    paths = paths or {}
    limits = limits or {}
    lines = ["module %s %s;" % (name, cell.head), cell.body.rstrip("\n"),
             "  specify"]
    for i, p in enumerate(cell.paths):
        lines.append("    " + path_text(p, paths.get(i)))
    for (s, d), (r, e) in sorted((pulses or {}).items()):
        lines.append("    specparam PATHPULSE$%s$%s = %s;" % (
            s, d, ns(r) if r == e else "(%s, %s)" % (ns(r), ns(e))))
    for i, c in enumerate(cell.checks):
        lines.append("    " + check_text(c, limits.get(i, c.limits)))
    lines.append("  endspecify")
    lines.append("endmodule\n")
    return "\n".join(lines)


def library_text(names):
    """The cells of a tier, with default delays (replaces gen_nl.CELLS_P)"""
    out = ["// Module paths and timing checks annotated by SDF (tiers "
           "S1D, S1E, S1C)"]
    for n in names:
        out.append(module_text(CELLS[n], n))
    return "\n".join(out) + "\n"




# the spellings the SDF may use for the conditions of the cell paths
COND_FORMS = {
    "i1": ["i1", "(i1)", "i1 == 1'b1"],
    "i2": ["i2", "(i2)", "i2 == 1'b1"],
    "i0 == i1": ["i0 == i1", "i0==i1", "(i0 == i1)", "( i0 ==i1 )"],
}


def cell_ports(cell):
    """Port names of a cell, in declaration order (the port index of the
    annotation records)"""
    head = re.sub(r"#\(.*?\)", "", cell.head, flags=re.S)
    body = head[head.index("(") + 1:head.rindex(")")]
    names = []
    for piece in body.split(","):
        piece = re.sub(r"\b(output|input)\b", "", piece)
        piece = re.sub(r"\[[^\]]*\]", "", piece).strip()
        if piece:
            names.append(piece)
    return names


for _c in CELLS.values():
    _c.ports = cell_ports(_c)


def nominal_offsets(items):
    """net -> (edge of clk, delay in ps): where the output of a flip-flop of
    clk (or a buffer of one) changes after that edge"""
    from . import svir
    off = {}

    def par(it, name, default):
        for lp in it.params:
            if lp.name == name:
                return lp.value
        return default

    for it in svir.walk_items(items):
        if not isinstance(it, svir.SInst):
            continue
        pm = {p.formal: p.actual for p in it.ports}
        if it.module == "fz_dff" and pm.get("c") == "clk":
            off[pm["q"]] = ("n" if par(it, "is_c_inv", 0) else "p",
                            par(it, "dq", 100))
        elif it.module == "fz_dffs" and pm.get("c") == "clk":
            off[pm["q"]] = ("p", 100)
        elif (it.module in CHECK_CELLS and it.module != "fz_dffn") \
                or it.module == "fz_dffp":
            off[pm["q"]] = ("p", 50)
        elif it.module == "fz_bufd" and pm.get("i") in off:
            e, d0 = off[pm["i"]]
            off[pm["o"]] = (e, d0 + par(it, "d", 1000))
    return off


# ------------------------------------------------------------- the model

def term_ok(term_bit, sdf_bit):
    return sdf_bit is None or term_bit is None or sdf_bit == term_bit


def edge_ok(sdf_edge, ev_edge):
    """An SDF edge against the edge of a path or of a check event"""
    if not sdf_edge:
        return True
    if sdf_edge in ("posedge", "01"):
        return ev_edge in ("posedge", "edge")
    if sdf_edge in ("negedge", "10"):
        return ev_edge in ("negedge", "edge")
    return ev_edge == "edge"


def vals_text(v12):
    return " ".join("-" if v is None else str(v * 1000) for v in v12)


# SDF check -> (check kind, first SDF value, count, first limit, count)
TMAP = {
    "SETUP": [("setup", 0, 1, 0, 1), ("setuphold", 0, 1, 0, 2)],
    "HOLD": [("hold", 0, 1, 0, 1), ("setuphold", 0, 1, 1, 2)],
    "SETUPHOLD": [("setup", 0, 1, 0, 1), ("hold", 1, 1, 0, 1),
                  ("setuphold", 0, 2, 0, 2)],
    "RECOVERY": [("recovery", 0, 1, 0, 1), ("recrem", 0, 1, 0, 2)],
    "REMOVAL": [("removal", 0, 1, 0, 1), ("recrem", 0, 1, 1, 2)],
    "RECREM": [("recovery", 0, 1, 0, 1), ("removal", 1, 1, 0, 1),
               ("recrem", 0, 2, 0, 2)],
    "SKEW": [("skew", 0, 1, 0, 1)],
    "WIDTH": [("width", 0, 1, 0, 1)],
    "PERIOD": [("period", 0, 1, 0, 1)],
}


class Inst:
    """One cell instance and its annotated state"""
    def __init__(self, label, module):
        self.label, self.module = label, module
        self.cell = CELLS[module]
        self.paths = []         # per path {bit or None: 12 values}
        for p in self.cell.paths:
            v12 = expand(p.vals)
            bits = [0, 1] if (p.dbit is None and self.cell.out_w == 2) \
                else [None]
            self.paths.append({b: list(v12) for b in bits})
        self.pulse = {}         # (src, dst) -> (reject, error)
        self.limits = [list(c.limits) for c in self.cell.checks]
        self.nets = {}          # (port, bit) -> 12 values of the net delay
        self.lines = []         # gold record lines
        self.dirty = False

    def default_state(self):
        return not self.dirty


class Gen:
    """The SDF side files of one case"""

    def __init__(self, case):
        self.case = case
        self.tier = case.tier
        r = self.rng = prng.Rng(prng.mix64(
            case.seed ^ 0x736466 ^ (sum(map(ord, case.tier)) * 977)))
        self.divider = "." if r.chance(20) else "/"
        self.timescale = r.choice(["1ps", "1ns", "10 ps"])
        if icarus_profile() and self.timescale == "10 ps":
            self.timescale = "1ps"
        self.mtm = r.weighted([("typ", 70), ("min", 15), ("max", 15)])
        self.scope_cli = r.chance(25)
        self.zero_ok = "paths:once" in case.features
        self.iv = icarus_profile()
        self.insts = {}
        self.off = {}
        self.near = set()       # path cells whose sources change close together
        self.zero_pct = 8
        self.cells = {}         # label -> SInst
        self.drv = {}           # net -> (label, port, bit)
        self.drvs = {}          # net -> all its drivers (a multi-source net)
        self.text = []          # the CELL entries
        self.nic = 0
        self._scan()

    # ------------------------------------------------------------ design
    def _scan(self):
        from . import svir
        top = next(m for m in self.case.design.modules
                   if m.name == self.case.design.top)
        self.off = nominal_offsets(top.items)
        for it in svir.walk_items(top.items):
            if isinstance(it, svir.SInst) and it.module in ("fz_lut2p",
                                                            "fz_lut4p"):
                pm = [p.actual for p in it.ports if p.formal in ("i0", "i1")]
                o = [self.off.get(n) for n in pm]
                if all(o) and o[0][0] == o[1][0] \
                        and 0 < abs(o[0][1] - o[1][1]) <= 150:
                    self.near.add(it.label)
        for it in svir.walk_items(top.items):
            if not isinstance(it, svir.SInst):
                continue
            self.cells[it.label] = it
            if it.module == "fz_carry4":
                continue
            for pm in it.ports:
                if pm.formal in ("o", "q") or (
                        it.module == "fz_glt_p"
                        and pm.formal in ("g_pulse", "g_dbl", "y")):
                    names = svir.pm_names(pm)
                    for k, nm in enumerate(reversed(names)):
                        self.drv[nm] = (it.label, pm.formal,
                                        k if len(names) > 1 else None)
                        self.drvs[nm] = [self.drv[nm]]
            if it.module == "fz_msrc":
                # two buffers inside the cell drive its output: the sources
                # of an INTERCONNECT are the two buffers
                o = [pm.actual for pm in it.ports if pm.formal == "o"][0]
                self.drvs[o] = [("%s.%s" % (it.label, sub), "o", None)
                                for sub in ("a", "b")]
                self.drv[o] = self.drvs[o][0]

    def inst(self, label):
        if label not in self.insts:
            self.insts[label] = Inst(label, self.cells[label].module)
        return self.insts[label]

    def of_module(self, module):
        return [l for l, c in self.cells.items() if c.module == module]

    # ------------------------------------------------------------ values
    def pick(self):
        r = self.rng
        if self.zero_ok and r.chance(self.zero_pct):
            return 0
        return r.choice(GRID)

    def triple(self):
        r = self.rng
        a = sorted([self.pick(), self.pick(), self.pick()])
        if r.chance(25) and not self.iv:
            a[r.below(3)] = None
        return a

    def delval(self, empty=True):
        k = self.rng.below(100)
        if empty and k < 10 and not self.iv:
            return None
        if k < 45:
            v = self.pick()
            return [v, v, v]
        return self.triple()

    def sel(self, dv):
        return None if dv is None else dv[SEL[self.mtm]]

    def delvals(self, n, empty=True):
        vals = [self.delval(empty) for _ in range(n)]
        if all(self.sel(v) is None for v in vals):
            v = self.pick()
            vals[self.rng.below(n)] = [v, v, v]
        return vals

    def num(self, ps):
        if self.timescale == "1ps":
            return "%d" % ps
        if self.timescale == "10 ps":
            return "%g" % (ps / 10.0)
        return ("%.3f" % (ps / 1000.0)).rstrip("0").rstrip(".") or "0"

    def dv_text(self, dv):
        if dv is None:
            return "()"
        if dv[0] == dv[1] == dv[2] and dv[0] is not None:
            return "(%s)" % self.num(dv[0])
        return "(%s)" % ":".join("" if v is None else self.num(v)
                                 for v in dv)

    def dl_text(self, vals):
        return " ".join(self.dv_text(v) for v in vals)

    def pt(self, name, bit=None, edge=""):
        t = name if bit is None else "%s[%d]" % (name, bit)
        return "(%s %s)" % (edge, t) if edge else t

    def hp(self, label, port=None, bit=None):
        label = label.replace(".", self.divider)
        s = "%s%s%s" % (label, self.divider, port) if port else label
        return s if bit is None else "%s[%d]" % (s, bit)

    # ------------------------------------------------------- IOPATH model
    def match_paths(self, I, src, dst, cond):
        out = []
        for n, p in enumerate(I.cell.paths):
            if p.src != src[0] or p.dst != dst[0]:
                continue
            if not term_ok(p.dbit, dst[1]):
                continue
            if not edge_ok(src[1], p.edge or "level"):
                continue
            if cond == "ELSE" and p.cond != "ifnone":
                continue
            if cond not in (None, "ELSE") and p.cond != cond[0]:
                continue
            out.append(n)
        return out

    def merge(self, old, e12, incr):
        new = list(old)
        for i in range(12):
            if e12[i] is None:
                continue
            new[i] = max(old[i] + e12[i], 0) if incr else max(e12[i], 0)
        return new

    def apply_iopath(self, I, src, dst, cond, vals, incr):
        e12 = expand([self.sel(v) for v in vals])
        lines = []
        for n in self.match_paths(I, src, dst, cond):
            for b in I.paths[n]:
                if dst[1] is not None and b is not None and b != dst[1]:
                    continue
                I.paths[n][b] = self.merge(I.paths[n][b], e12, incr)
            I.dirty = True
            lines.append("P %d %s %s %s %s" % (
                n, "-" if dst[1] is None else dst[1],
                "-" if src[2] is None else src[2], "I" if incr else "A",
                vals_text(e12)))
        I.lines += lines
        return len(lines)

    def gen_iopath(self, I, wild=False, incr_ok=True):
        """One IOPATH record for instance I: (text, applier)"""
        r = self.rng
        c = I.cell
        n = r.below(len(c.paths))
        while self.iv and c.name == "fz_lut4p" and c.paths[n].src == "i3":
            # Icarus cannot match a path with a condition `i0 == i1`
            n = r.below(len(c.paths))
        p = c.paths[n]
        edge = ""
        if p.edge:
            edge = r.weighted([("", 20), ("posedge", 45),
                               ("" if self.iv else "01", 20),
                               ("posedge" if self.iv else "negedge", 15)])
        elif r.chance(4) and not self.iv:
            edge = "posedge"
        sbit = None
        dbit = p.dbit
        if p.dbit is None and c.out_w == 2:
            dbit = r.weighted([(None, 40), (0, 30), (1, 30)])
        elif p.dbit is not None:
            dbit = p.dbit if r.chance(60) else None
            if r.chance(5):
                dbit = 1 - p.dbit
        if self.iv:
            dbit = None
        cond = None
        ctext = None
        if p.cond == "ifnone":
            if r.chance(60) and not self.iv:
                cond = "ELSE"
        elif p.cond:
            if r.chance(60):
                form = COND_FORMS[p.cond][0] if self.iv \
                    else r.choice(COND_FORMS[p.cond])
                cond = (p.cond, form)
                ctext = form
        if r.chance(3) and cond is None and not self.iv:
            cond = ("i3", "i3")                 # matches no path
            ctext = "i3"
        incr = incr_ok and r.chance(20) and not self.iv
        matched = self.match_paths(I, (p.src, edge, sbit), (p.dst, dbit),
                                   cond)
        if incr:
            lo = 0
            if not wild and matched:
                lo = min(v for m in matched for b in I.paths[m]
                         for v in I.paths[m][b])
            if r.chance(50):
                v = r.choice([-k for k in GRID if k <= lo] + [50, 100, 150])
                vals = [[v, v, v]]
            else:
                vals = []
                for _ in range(12):
                    if r.chance(15):
                        vals.append(None)
                    else:
                        v = r.choice([-k for k in GRID if k <= lo] +
                                     [0, 50, 100, 200])
                        vals.append([v, v, v])
                if all(v is None for v in vals):
                    vals[0] = [50, 50, 50]
        else:
            vals = self.delvals(r.weighted(
                [(1, 30), (2, 25)] if self.iv else
                [(1, 30), (2, 25), (3, 15), (6, 10), (12, 20)]))
        body = "(IOPATH %s %s %s)" % (
            self.pt(p.src, sbit, edge), self.pt(p.dst, dbit),
            self.dl_text(vals))
        if cond == "ELSE":
            body = "(CONDELSE %s)" % body
        elif ctext:
            body = "(COND %s %s)" % (ctext, body)
        return body, incr, (lambda J, s=(p.src, edge, sbit),
                            d=(p.dst, dbit), cd=cond, v=vals, i=incr:
                            self.apply_iopath(J, s, d, cd, v, i))

    # ---------------------------------------------------------- entries
    def entry(self, celltype, inst, items):
        """items: [(incr or None for tchecks/pulses, text)] grouped into
        DELAY blocks"""
        if not items:
            return
        t = '(CELL (CELLTYPE "%s") (INSTANCE %s)\n' % (celltype, inst)
        for kind, texts in items:
            if kind == "TC":
                t += "  (TIMINGCHECK %s)\n" % " ".join(texts)
            elif kind == "PULSE":
                t += "  (DELAY %s)\n" % " ".join(texts)
            else:
                t += "  (DELAY (%s %s))\n" % (kind, " ".join(texts))
        t += ")"
        self.text.append(t)

    def blocks(self, recs):
        """Group (incr, text) records in file order into blocks of the same
        delay type"""
        out = []
        for incr, text in recs:
            k = "INCREMENT" if incr else "ABSOLUTE"
            if out and out[-1][0] == k and self.rng.chance(60):
                out[-1][1].append(text)
            else:
                out.append((k, [text]))
        return out

    def do_inst_entry(self, label, tier_e):
        r = self.rng
        I = self.inst(label)
        recs = []
        # sources a few picoseconds apart: more zero delays (a zero and a
        # non-zero path with near-simultaneous sources)
        self.zero_pct = 0 if I.module in GLITCH_CELLS else \
            30 if label in self.near else 8
        for _ in range(r.range(1, 4) if label not in self.near
                       else r.range(2, 5)):
            if tier_e and r.chance(25) and I.cell.name in PATH_CELLS \
               and not self.iv:
                recs.append(self.gen_device(I))
            else:
                text, incr, app = self.gen_iopath(I)
                app(I)
                recs.append((incr, text))
        for incr, text, app in self.port_recs.pop(label, []):
            app()
            recs.append((incr, text))
        self.entry(I.module, "dut" + self.divider + label
                   if not self.scope_cli else label, self.blocks(recs))

    # ------------------------------------------------------------ DEVICE
    def gen_device(self, I):
        r = self.rng
        c = I.cell
        port = next(x for x in ("q", "o", "y") if x in c.ports)
        if r.chance(20):
            port = None
        vals = self.delvals(r.weighted([(1, 40), (2, 25), (3, 15),
                                        (6, 10), (12, 10)]))
        e12 = expand([self.sel(v) for v in vals])
        for p, bits in zip(c.paths, I.paths):
            if port is not None and p.dst != port:
                continue
            for b in bits:
                bits[b] = self.merge(bits[b], e12, False)
        I.dirty = True
        I.lines.append("D %s A %s" % (
            "-" if port is None else c.ports.index(port), vals_text(e12)))
        return (False, "(DEVICE %s%s)" % ((port + " ") if port else "",
                                           self.dl_text(vals)))

    # ------------------------------------------------------ net delays
    def load_ports(self):
        """Input ports of path cells that can take a net delay: (label,
        port, net).  Clocks stay out (a delayed clock moves the sampling
        edge into the data changes of the same step)."""
        out = []
        for label in sorted(self.cells):
            it = self.cells[label]
            if it.module not in PATH_CELLS:
                continue
            for pm in it.ports:
                if pm.formal in ("c", "o", "q", "g_pulse", "g_dbl", "y") \
                        or pm.actual.startswith("{"):
                    continue
                out.append((label, pm.formal, pm.actual))
        return out

    def apply_net(self, label, port, e12, incr, src):
        I = self.inst(label)
        key = (port, None)
        I.nets[key] = self.merge(I.nets.get(key, [0] * 12), e12, incr)
        I.dirty = True
        idx = I.cell.ports.index(port)
        if src is None:
            s = "- - -"
        else:
            sl, sp, sb = src
            s = "W.fz_tb.dut.%s %s %s" % (sl, sp, "-" if sb is None else sb)
        I.lines.append("N %d - %s %s %s" % (idx, s, "I" if incr else "A",
                                            vals_text(e12)))

    def plan_nets(self):
        """PORT records go with their instance, INTERCONNECT and NETDELAY
        with the design instance.  Returns nothing, fills port_recs and
        top_recs (each (incr, text, applier))"""
        r = self.rng
        loads = self.load_ports()
        r.shuffle(loads)
        # equal delays: one delay list for many stages (their due times
        # coincide), and a zero delay on one transition
        uni = None
        if r.chance(35):
            uni = r.choice([[50], [100], [150], [100, 100], [200, 200],
                            [100, 100, 100]])
        nload = r.range(2, 9) if not r.chance(30) else r.range(9, 24)
        for label, port, net in loads[:nload]:
            self.zero_pct = 0 if self.cells[label].module in GLITCH_CELLS \
                else 8
            drv = self.drv.get(net)
            forms = ["PORT", "NETDELAY"]
            if drv is not None and drv[0] != label:
                forms += ["IC", "IC"]
            if self.iv:
                if drv is None or drv[0] == label or drv[2] is not None:
                    continue
                forms = ["IC"]
            form = r.choice(forms)
            multi = form == "IC" and len(self.drvs.get(net, ())) > 1
            for k in range(2 if (multi or r.chance(25)) and not self.iv
                           else 1):
                incr = k == 1 and r.chance(60)
                if multi:
                    drv = self.drvs[net][k]
                n = r.weighted([(1, 40), (2, 25)] if self.iv else
                               [(1, 40), (2, 25), (3, 15), (6, 10),
                                (12, 10)])
                if incr:
                    n = 1
                vals = self.delvals(n, empty=not incr)
                if uni is not None and not incr and r.chance(80):
                    vals = [[v, v, v] for v in uni]
                elif self.zero_ok and not incr and r.chance(25) \
                        and self.zero_pct:
                    n = r.choice([2, 3, 6])
                    vals = self.delvals(n, empty=False)
                    vals[r.below(n)] = [0, 0, 0]
                e12 = expand([self.sel(v) for v in vals])
                src = None
                if form == "IC":
                    src = drv
                    text = "(INTERCONNECT %s %s %s)" % (
                        self.hp(drv[0], drv[1], drv[2]),
                        self.hp(label, port), self.dl_text(vals))
                elif form == "PORT":
                    text = "(PORT %s %s)" % (port, self.dl_text(vals))
                else:
                    text = "(NETDELAY %s %s)" % (self.hp(label, port),
                                                 self.dl_text(vals))

                def app(label=label, port=port, e12=e12, incr=incr,
                        src=src):
                    self.apply_net(label, port, e12, incr, src)
                rec = (incr, text, app)
                if form == "PORT":
                    self.port_recs.setdefault(label, []).append(rec)
                else:
                    self.top_recs.append(rec)

    # ---------------------------------------------------- timing checks
    def gen_tcheck(self, I, wild=False):
        r = self.rng
        c = I.cell
        n = r.below(len(c.checks))
        chk = c.checks[n]
        kinds = {"setup": ["SETUP", "SETUPHOLD"],
                 "hold": ["HOLD", "SETUPHOLD"],
                 "setuphold": ["SETUP", "HOLD", "SETUPHOLD"],
                 "recovery": ["RECOVERY", "RECREM"],
                 "removal": ["REMOVAL", "RECREM"],
                 "recrem": ["RECOVERY", "REMOVAL", "RECREM"],
                 "skew": ["SKEW"], "width": ["WIDTH"],
                 "period": ["PERIOD"]}[chk.kind]
        sk = r.choice(kinds)
        if chk.kind in ("width", "period"):
            evs = [chk.ev[0]]
        elif chk.kind == "setup":
            evs = [chk.ev[0], chk.ev[1]]       # data, reference
        else:
            evs = [chk.ev[1], chk.ev[0]]       # data, reference

        def spell(ev):
            edge, port = ev[0], ev[1]
            if not edge:
                return port, ""
            k = r.below(100)
            if k < 60:
                return self.pt(port, None, edge), edge
            if k < 80:
                return self.pt(port, None, "01" if edge == "posedge"
                               else "10"), "01" if edge == "posedge" \
                    else "10"
            return port, ""
        sp = [spell(e) for e in evs]
        two = sk in ("SETUPHOLD", "RECREM")
        edge_vals = None if wild else self.boundary(I, chk, sk)
        if sk == "WIDTH":
            # the pulses of clk are 10 ns wide: limits at the boundary
            dom = [200, 500, 1000, 5000, 9000, 11000, 9999, 10000, 10001]
        elif sk == "PERIOD":
            dom = [3000, 8000, 19000, 21000, 19999, 20000, 20001]
        elif sk == "SKEW":
            dom = [2000, 5000, 9000, 12000]
        else:
            dom = list(GRID) + [0, 600, 800, 1000]
        if two:
            if c.delayed and sk == "SETUPHOLD" and r.chance(60):
                k = 50 * r.range(0, 5) + 7
                m = 50 * r.range(1, 6)
                if r.chance(50):
                    s, h = -k, k + m
                else:
                    s, h = k + m, -k
                vals = [[s, s, s], [h, h, h]]
            else:
                vals = [[x] * 3 for x in (r.choice(dom), r.choice(dom))]
        else:
            vals = [[r.choice(dom)] * 3]
        if edge_vals:
            vals = edge_vals
        text = "(%s %s%s)" % (sk, " ".join(t for t, _ in sp),
                              " " + self.dl_text(vals))
        sevs = [(e[1], x[1]) for e, x in zip(evs, sp)]
        return text, (lambda J, sk=sk, sevs=sevs, v=vals:
                      self.apply_tcheck(J, sk, sevs, v))

    def boundary(self, I, chk, sk):
        """Limits at the exact distance of the data events of a check, one
        picosecond either way (a violation needs the distance to be less
        than the limit, 1800-2017 31.3): for SETUP, HOLD and SETUPHOLD of a
        cell whose data comes from a flip-flop (or a buffer of one) of known
        delay, the next data event after the reference edge is D (same edge
        of clk) or 10 ns + D (the other edge) later, the last one before it
        20 ns - D or 10 ns - D earlier.  None when the model does not know."""
        r = self.rng
        if sk not in ("SETUP", "HOLD", "SETUPHOLD") or \
           chk.kind not in ("setup", "hold", "setuphold") or \
           I.cell.delayed or not r.chance(45):
            return None
        pm = {p.formal: p.actual for p in self.cells[I.label].ports}
        o = self.off.get(pm.get("d"))
        if not o:
            return None
        ref = chk.ev[1] if chk.kind == "setup" else chk.ev[0]
        er = "p" if ref[0] == "posedge" else "n"
        same = o[0] == er
        after = o[1] if same else 10000 + o[1]
        before = (20000 if same else 10000) - o[1]
        dl = lambda: r.choice((-1, 0, 0, 1))
        if sk == "SETUP":
            return [[before + dl()] * 3]
        if sk == "HOLD":
            return [[after + dl()] * 3]
        return [[before + dl()] * 3, [after + dl()] * 3]

    def apply_tcheck(self, I, sk, sevs, vals):
        """sevs: (port, SDF edge) of the data and the reference event"""
        sel = [self.sel(v) for v in vals]
        cnt = 0
        for n, chk in enumerate(I.cell.checks):
            for kind, s0, ns_, d0, nd in TMAP[sk]:
                if chk.kind != kind:
                    continue
                if chk.kind in ("width", "period"):
                    pairs = [(chk.ev[0], sevs[0])]
                else:
                    di = 0 if chk.kind == "setup" else 1
                    pairs = [(chk.ev[di], sevs[0]),
                             (chk.ev[1 - di], sevs[1])]
                if not all(e[1] == s[0] and edge_ok(s[1], e[0] or "level")
                           for e, s in pairs):
                    continue
                v = [None] * nd
                for i in range(ns_):
                    v[d0 + i] = sel[s0 + i]
                for i in range(nd):
                    if v[i] is not None:
                        I.limits[n][i] = v[i]
                I.dirty = True
                I.lines.append("T %d A %s" % (n, " ".join(
                    "-" if x is None else str(x * 1000) for x in v)))
                cnt += 1
        return cnt

    # ----------------------------------------------------------- pulses
    def pulse_pass(self, labels):
        r = self.rng
        for label in labels:
            if not r.chance(80 if label in self.near else 35):
                continue
            I = self.inst(label)
            pairs = []
            for p in I.cell.paths:
                if (p.src, p.dst) not in pairs:
                    pairs.append((p.src, p.dst))
            src, dst = r.choice(pairs)
            idxs = [n for n, p in enumerate(I.cell.paths)
                    if (p.src, p.dst) == (src, dst)]
            allv = [v for n in idxs for b in I.paths[n]
                    for v in I.paths[n][b]]
            lo = min(allv)
            if lo <= 0:
                continue
            uniform = len(idxs) == 1 and len(set(allv)) == 1
            if uniform and r.chance(50):
                pct = r.choice([20, 40, 50, 60, 80, 100])
                lim = lo * pct // 100
                I.pulse[(src, dst)] = (lim, lim)
                I.lines += ["U %d %% %d %d" % (n, pct, pct) for n in idxs]
                text = "(PATHPULSEPERCENT %s %s (%d))" % (src, dst, pct)
            else:
                lim = r.choice([0] + [g for g in GRID if g <= lo])
                I.pulse[(src, dst)] = (lim, lim)
                I.lines += ["U %d A %d %d" % (n, lim * 1000, lim * 1000)
                            for n in idxs]
                v = "(%s)" % self.num(lim)
                text = "(PATHPULSE %s %s %s%s)" % (
                    src, dst, v, (" " + v) if r.chance(50) else "")
            I.dirty = True
            self.entry(I.module, self.inst_path(label),
                       [("PULSE", [text])])

    def inst_path(self, label):
        return label if self.scope_cli else "dut" + self.divider + label

    # ------------------------------------------------------------ build
    def build(self):
        r = self.rng
        tier = self.tier
        self.port_recs = {}
        self.top_recs = []
        slots = []
        if tier == "S1C":
            ccells = [l for l, c in self.cells.items()
                      if c.module in CHECK_CELLS]
            pcells = [l for l, c in self.cells.items()
                      if c.module in PATH_CELLS]
            ann = [l for l in ccells if r.chance(80)]
            ann += [l for l in pcells if r.chance(8)]
            mods = sorted({self.cells[l].module for l in ccells})
        else:
            pcells = [l for l, c in self.cells.items()
                      if c.module in PATH_CELLS]
            ann = [l for l in pcells
                   if r.chance(90 if l in self.near else 60)]
            mods = sorted({self.cells[l].module for l in pcells})
        slots += [("i", l) for l in ann]
        for m in mods:
            if r.chance(25) and not self.iv:
                slots.append(("w", m))
        if tier == "S1E":
            self.plan_nets()
            for l in self.port_recs:
                if ("i", l) not in slots:
                    slots.append(("i", l))
            if self.top_recs:
                slots.append(("t", None))
        r.shuffle(slots)
        for kind, what in slots:
            if kind == "i":
                self.inst_entry(what)
            elif kind == "w":
                self.wild_entry(what)
            else:
                recs = []
                for incr, text, app in self.top_recs:
                    app()
                    recs.append((incr, text))
                self.entry("m0", "" if self.scope_cli else "dut",
                           self.blocks(recs))
        if tier == "S1D" and not self.iv:
            self.pulse_pass([l for l in ann if self.cells[l].module
                             in PATH_CELLS])
        return self

    def inst_entry(self, label):
        r = self.rng
        I = self.inst(label)
        if self.tier == "S1C":
            self.tcheck_entry(I, [label], self.inst_path(label))
            return
        self.do_inst_entry(label, self.tier == "S1E")

    def wild_entry(self, module):
        r = self.rng
        labels = self.of_module(module)
        I0 = self.inst(labels[0])
        if self.tier == "S1C":
            self.tcheck_entry(I0, labels, "*", wild_celltype=module)
            return
        recs = []
        self.zero_pct = 0 if module in GLITCH_CELLS else 8
        for _ in range(r.range(1, 2)):
            text, incr, app = self.gen_iopath(I0, wild=True)
            # state of the first instance was only used for the range of
            # the values: increments of a wildcard are positive
            for l in labels:
                app(self.inst(l))
            recs.append((incr, text))
        self.entry(module, "*", self.blocks(recs))

    def tcheck_entry(self, I, labels, inst, wild_celltype=None):
        r = self.rng
        texts = []
        celltype = wild_celltype or I.module

        def flush():
            if texts:
                self.entry(celltype, inst, [("TC", list(texts))])
                del texts[:]

        for _ in range(r.range(1, 4)):
            if r.chance(12) or not I.cell.checks:
                text, incr, app = self.gen_iopath(I, wild=bool(wild_celltype),
                                                  incr_ok=False)
                for l in labels:
                    app(self.inst(l))
                flush()
                self.entry(celltype, inst, self.blocks([(False, text)]))
                continue
            text, app = self.gen_tcheck(I)
            for l in labels:
                app(self.inst(l))
            texts.append(text)
        flush()

    # ---------------------------------------------------------- outputs
    def sdf_file(self):
        head = ['(DELAYFILE', ' (SDFVERSION "3.0")', ' (DESIGN "fz_tb")',
                ' (DIVIDER %s)' % self.divider,
                ' (TIMESCALE %s)' % self.timescale]
        return "\n".join(head + [" " + t.replace("\n", "\n ")
                                 for t in self.text] + [")"]) + "\n"

    def gold(self):
        """The expected records.  HDLFUZZ_SDF_BUG=records-swap01 swaps the
        first two values (01 and 10) of every path record: the seeded bug
        that shows the records check finds a wrong transition index"""
        bug = os.environ.get("HDLFUZZ_SDF_BUG") == "records-swap01"
        out = []
        for label in sorted(self.insts):
            I = self.insts[label]
            if I.lines:
                out.append("I W.fz_tb.dut.%s" % label)
                for ln in I.lines:
                    w = ln.split()
                    if bug and w[0] == "P":
                        w[5], w[6] = w[6], w[5]
                        ln = " ".join(w)
                    out.append(ln)
        return "\n".join(out) + "\n"

    def baked(self, dut_text):
        """The design with the annotated values in per-instance cell copies"""
        mods = []
        ren = {}
        bufs = {}
        for k, label in enumerate(sorted(self.insts)):
            I = self.insts[label]
            if not I.dirty:
                continue
            cell = I.cell
            paths = {}
            for n, p in enumerate(cell.paths):
                st = I.paths[n]
                if all(v == expand(p.vals) for v in st.values()):
                    continue
                vs = list(st.values())
                if len(st) == 2 and vs[0] == vs[1]:
                    paths[n] = vs[0]
                elif len(st) == 1:
                    paths[n] = vs[0]
                else:
                    paths[n] = dict(st)
            limits = {n: l for n, l in enumerate(I.limits)
                      if l != cell.checks[n].limits}
            if os.environ.get("HDLFUZZ_SDF_BUG") == "baked-swap01":
                # seeded bug: the oracle has 01 and 10 the wrong way round
                for n, v in list(paths.items()):
                    vs = [v] if isinstance(v, list) else list(v.values())
                    for x in vs:
                        x[0], x[1] = x[1], x[0]
            name = "%s_b%d" % (cell.name, k)
            if paths or limits or I.pulse:
                mods.append(module_text(cell, name, paths, I.pulse, limits))
                ren[label] = name
            for (port, bit), v12 in sorted(I.nets.items()):
                if any(v12):
                    bufs.setdefault(label, []).append((port, v12))
        text = dut_text
        icmods = []
        for label in sorted(set(ren) | set(bufs)):
            lines = text.split("\n")
            i = next(j for j, l in enumerate(lines)
                     if re.match(r"  \w+ (#\(.*\) )?%s \($" % re.escape(label),
                                 l))
            j = i
            while not lines[j].endswith(");"):
                j += 1
            if label in ren:
                lines[i] = re.sub(r"^  \w+", "  " + ren[label], lines[i])
            pre = []
            for port, v12 in bufs.get(label, []):
                self.nic += 1
                net = None
                for q in range(i + 1, j + 1):
                    m = re.match(r"(\s+\.%s\()(\w+)(\).*)$" % port, lines[q])
                    if m:
                        net = m.group(2)
                        lines[q] = m.group(1) + net + "__ic%d" % self.nic + m.group(3)
                        break
                mod = "fz_ic%d" % self.nic
                icmods.append(
                    "module %s (output o, input i);\n  assign o = i;\n"
                    "  specify\n    (i => o) = %s;\n  endspecify\nendmodule\n"
                    % (mod, lit(v12)))
                pre.append("  wire %s__ic%d;\n  %s u_%s (.o(%s__ic%d), .i(%s));"
                           % (net, self.nic, mod, mod, net, self.nic, net))
            if pre:
                lines[i:i] = ["\n".join(pre)]
            text = "\n".join(lines)
        lib = "`timescale 1ns/1ps\n" + "\n".join(mods + icmods) + \
            "`timescale 1ps/1ps\n"
        return text.replace("module m0 (", lib + "module m0 (", 1)


def side_files(case, dut_text):
    """{file name: text} and the run-block additions of an SDF tier case"""
    g = Gen(case).build()
    files = {"sdf.sdf": g.sdf_file(), "baked.sv": g.baked(dut_text),
             "records.gold": g.gold()}
    meta = {"sdf_arg": ("fz_tb.dut=sdf.sdf" if g.scope_cli else "sdf.sdf"),
            "sdf_delay": g.mtm, "baked_files": ["baked.sv", "tb.sv"],
            "records_gold": "records.gold", "sdf_tier": case.tier}
    return files, meta
