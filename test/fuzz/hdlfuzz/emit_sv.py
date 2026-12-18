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

"""SV IR -> SystemVerilog text (dut.sv, tb.sv).  Deterministic; every
operator is parenthesised, so the text has no precedence question."""

from .svir import (SvT, SvStruct, SvMem, SRef, SConst, SGVar, SIdx, SBsel,
                   SPsel,
                   SIpsel, SFsel, SMsel, SCat, SRep, SUn, SBin, SCond, SCast,
                   SSvaFn, SAsg, SDisplay, SImmAssert, SIf, SCase, SAssign,
                   SComb, SFF, SInit, SInst, SGenFor, SGenIf, SMonitor,
                   SAssertProp, TB_NAME, FIRST_NS, width)

TIMESCALE = "`timescale 1ns/1ns\n"


def vdecl(t):
    """Type text of a packed vector or struct type."""
    if isinstance(t, SvStruct):
        return t.name
    base = "bit" if t.bit else "logic"
    if t.signed:
        base += " signed"
    if t.scalar:
        return base
    return "%s [%d:0]" % (base, t.w - 1)


def const(t, v):
    s = "s" if t.signed else ""
    if t.w > 16 and all(c in "01" for c in v) and t.w % 4 == 0:
        return "%d'%sh%s" % (t.w, s, "%0*x" % (t.w // 4, int(v, 2)))
    return "%d'%sb%s" % (t.w, s, v)


def gvar(g):
    if g.mul == 1:
        return g.var if g.add == 0 else "(%s + %d)" % (g.var, g.add)
    if g.mul == -1:
        return "(%d - %s)" % (g.add, g.var)
    return "(%d * %s + %d)" % (g.mul, g.var, g.add)


def expr(e):
    if isinstance(e, SRef):
        return e.name
    if isinstance(e, SConst):
        return const(e.t, e.value)
    if isinstance(e, SGVar):
        return gvar(e)
    if isinstance(e, SIdx):
        return str(e.value)
    if isinstance(e, SBsel):
        return "%s[%s]" % (expr(e.base), expr(e.idx))
    if isinstance(e, SPsel):
        return "%s[%d:%d]" % (expr(e.base), e.hi, e.lo)
    if isinstance(e, SIpsel):
        return "%s[%s %s %d]" % (expr(e.base), expr(e.start),
                                 "-:" if e.down else "+:", e.width)
    if isinstance(e, SFsel):
        return "%s.%s" % (expr(e.base), e.field)
    if isinstance(e, SMsel):
        return "%s[%s]" % (e.mem, expr(e.idx))
    if isinstance(e, SCat):
        return "{%s}" % ", ".join(expr(p) for p in e.parts)
    if isinstance(e, SRep):
        return "{%d{%s}}" % (e.n, expr(e.a))
    if isinstance(e, SUn):
        return "(%s%s)" % (e.op, expr(e.a))
    if isinstance(e, SBin):
        return "(%s %s %s)" % (expr(e.a), e.op, expr(e.b))
    if isinstance(e, SCond):
        return "(%s ? %s : %s)" % (expr(e.c), expr(e.a), expr(e.b))
    if isinstance(e, SCast):
        if e.kind == "size":
            return "%d'(%s)" % (e.t.w, expr(e.a))
        return "%s'(%s)" % (e.kind, expr(e.a))
    if isinstance(e, SSvaFn):
        if e.fn == "$past" and e.ticks > 0:
            return "$past(%s, %d)" % (expr(e.a), e.ticks)
        return "%s(%s)" % (e.fn, expr(e.a))
    raise NotImplementedError(repr(e))


def _display_stmt(s, p):
    if s.kind == "display":
        if s.args:
            fmt = "FZ R %%0d %%m %s %s" % (
                s.tag, " ".join("%b" for _ in s.args))
            args = ", ".join(["$time"] + [expr(a) for a in s.args])
        else:
            fmt = "FZ R %%0d %%m %s" % s.tag
            args = "$time"
        return '%s$display("%s", %s);' % (p, fmt, args)
    task = "$" + s.kind
    if s.args:
        fmt = "%%m %s %s" % (s.tag, " ".join("%b" for _ in s.args))
        args = ", ".join(expr(a) for a in s.args)
        return '%s%s("%s", %s);' % (p, task, fmt, args)
    return '%s%s("%%m %s");' % (p, task, s.tag)


def stmts(ss, ind):
    out = []
    p = " " * ind
    for s in ss:
        if isinstance(s, SAsg):
            out.append("%s%s %s %s;" % (p, expr(s.target),
                                        "<=" if s.nba else "=",
                                        expr(s.value)))
        elif isinstance(s, SDisplay):
            out.append(_display_stmt(s, p))
        elif isinstance(s, SImmAssert):
            hdr = "%sassert (%s)" % (p, expr(s.cond))
            if not s.pass_body and not s.fail_body:
                out.append(hdr + ";")
            elif not s.pass_body:
                out.append(hdr + " else begin")
                out += stmts(s.fail_body, ind + 2)
                out.append("%send" % p)
            elif not s.fail_body:
                out.append(hdr + " begin")
                out += stmts(s.pass_body, ind + 2)
                out.append("%send" % p)
            else:
                out.append(hdr + " begin")
                out += stmts(s.pass_body, ind + 2)
                out.append("%send else begin" % p)
                out += stmts(s.fail_body, ind + 2)
                out.append("%send" % p)
        elif isinstance(s, SIf):
            out.append("%sif (%s) begin" % (p, expr(s.cond)))
            out += stmts(s.then, ind + 2)
            if s.els:
                out.append("%send else begin" % p)
                out += stmts(s.els, ind + 2)
            out.append("%send" % p)
        elif isinstance(s, SCase):
            q = s.qual + " " if s.qual else ""
            out.append("%s%s%s (%s)" % (p, q, s.kind, expr(s.sel)))
            w = None
            for it in s.items:
                w = len(it.labels[0])
                labs = ", ".join("%d'b%s" % (len(l), l) for l in it.labels)
                out.append("%s  %s: begin" % (p, labs))
                out += stmts(it.body, ind + 4)
                out.append("%s  end" % p)
            if s.default is not None:
                out.append("%s  default: begin" % p)
                out += stmts(s.default, ind + 4)
                out.append("%s  end" % p)
            out.append("%sendcase" % p)
        else:
            raise NotImplementedError(repr(s))
    return out


def block(head, label, locs, body, ind=2):
    p = " " * ind
    out = ["%s%s begin : %s" % (p, head, label)]
    for l in locs:
        out.append("%s  %s %s;" % (p, vdecl(l.t), l.name))
    out += stmts(body, ind + 2)
    out.append("%send" % p)
    return out


def edge(e):
    return "posedge" if e == "pos" else "negedge"


def item(m, it, ind=2):
    p = " " * ind
    if isinstance(it, SAssign):
        return ["%sassign %s = %s;" % (p, expr(it.target), expr(it.value))]
    if isinstance(it, SComb):
        return block("always @*" if it.star else "always_comb", it.label,
                     it.locals, it.body, ind)
    if isinstance(it, SFF):
        clk_expr = ("%s[%d]" % (it.clock, it.clock_bit)
                    if it.clock_bit is not None else it.clock)
        sens = "%s %s" % (edge(it.edge), clk_expr)
        body = it.body
        if it.reset:
            act = it.reset.level == "1"
            if it.reset.asyn:
                sens += " or %s %s" % ("posedge" if act else "negedge",
                                       it.reset.signal)
            cond = SRef(SvT(1), it.reset.signal) if act else \
                SUn(SvT(1), "!", SRef(SvT(1), it.reset.signal))
            body = [SIf(cond, it.reset.body, it.body)]
        head = "%s @(%s)" % ("always" if it.plain else "always_ff", sens)
        return block(head, it.label, it.locals, body, ind)
    if isinstance(it, SInit):
        return block("initial", it.label, [], it.body, ind)
    if isinstance(it, SInst):
        pm = ",\n".join("%s    .%s(%s)" % (p, x.formal, x.actual)
                        for x in it.ports)
        ov = ""
        if it.params:
            ov = " #(%s)" % ", ".join(".%s(%d)" % (x.name, x.value)
                                      for x in it.params)
        return ["%s%s%s %s (\n%s);" % (p, it.module, ov, it.label, pm)]
    if isinstance(it, SGenFor):
        out = ["%sfor (genvar %s = 0; %s < %d; %s++) begin : %s" %
               (p, it.var, it.var, it.n, it.var, it.label)]
        for sub in it.items:
            out += item(m, sub, ind + 2)
        out.append("%send" % p)
        return out
    if isinstance(it, SGenIf):
        out = ["%sif (%s %s %d) begin : %s" % (p, it.param, it.op, it.value,
                                                it.label)]
        for sub in it.then:
            out += item(m, sub, ind + 2)
        out.append("%send else begin : %se" % (p, it.label))
        for sub in it.els:
            out += item(m, sub, ind + 2)
        out.append("%send" % p)
        return out
    if isinstance(it, SMonitor):
        return ['%salways @(%s) $display("FZ M %%0d %s.%s %%b", $time, %s);'
                % (p, it.signal, m.name, it.signal, it.signal)]
    if isinstance(it, SAssertProp):
        if it.op == "":
            prop = expr(it.conseq)
        elif it.op in ("|->", "|=>"):
            prop = "(%s) %s (%s)" % (expr(it.ante), it.op, expr(it.conseq))
        elif it.op == "##1|->":
            prop = "((%s) ##1 (%s)) |-> (%s)" % (
                expr(it.ante), expr(it.mid), expr(it.conseq))
        elif it.op == "|->##1":
            prop = "(%s) |-> ##1 (%s)" % (expr(it.ante), expr(it.conseq))
        else:
            raise NotImplementedError(it.op)
        dis = (" disable iff (%s)" % expr(it.disable)
               if it.disable is not None else "")
        hdr = "%s%s: %s property (@(%s %s)%s %s)" % (
            p, it.label, it.kind, edge(it.edge), it.clock, dis, prop)
        if not it.pass_body and not it.fail_body:
            return [hdr + ";"]
        if not it.pass_body:
            return [hdr + " else begin"] + stmts(it.fail_body, ind + 2) + [
                "%send" % p]
        if not it.fail_body:
            return [hdr + " begin"] + stmts(it.pass_body, ind + 2) + [
                "%send" % p]
        return ([hdr + " begin"] + stmts(it.pass_body, ind + 2) +
                ["%send else begin" % p] + stmts(it.fail_body, ind + 2) +
                ["%send" % p])
    raise NotImplementedError(repr(it))


def module(m):
    if m.raw:
        return m.raw
    out = []
    ports = ",\n".join("  %s %s %s" % ("input" if p.dir == "in" else "output",
                                       vdecl(p.t), p.name) for p in m.ports)
    hdr = ""
    if m.params:
        hdr = " #(%s)" % ", ".join("parameter int %s = %d" % (x.name, x.value)
                                   for x in m.params)
    out.append("module %s%s (\n%s);" % (m.name, hdr, ports))
    for td in m.typedefs:
        f = " ".join("%s %s;" % (vdecl(x.t), x.name) for x in td.fields)
        out.append("  typedef struct packed { %s } %s;" % (f, td.name))
    for lp in m.lparams:
        out.append("  localparam int %s = %d;" % (lp.name, lp.value))
    pnames = {p.name for p in m.ports}
    for s in m.signals:
        if s.name in pnames:
            continue
        if isinstance(s.t, SvMem):
            d = "  %s %s [0:%d]" % (vdecl(s.t.elem), s.name, s.t.depth - 1)
            if s.t.init is not None:
                d += " = '{default: %s}" % const(s.t.elem, s.t.init)
            out.append(d + ";")
            continue
        kw = vdecl(s.t)
        if s.net:
            kw = kw.replace("logic", "wire", 1)
        d = "  %s %s" % (kw, s.name)
        if s.init is not None:
            d += " = %s" % const(SvT(width(s.t)), s.init)
        out.append(d + ";")
    for it in m.items:
        out += item(m, it)
    out.append("endmodule")
    return "\n".join(out) + "\n"


def design(d):
    return TIMESCALE + "\n".join(module(m) for m in d.modules)


# ------------------------------------------------------------- testbench

def _cv(t, v):
    return "%d'b%s" % (len(v), v)


def testbench(case):
    tb = case.tb
    top = next(m for m in case.design.modules if m.name == case.design.top)
    P = tb.period_ns
    out = [TIMESCALE.rstrip(), "module %s;" % TB_NAME]
    outs = [p for p in top.ports if p.dir == "out"]
    clocks = {c.port: c for c in tb.clocks}
    for p in top.ports:
        if p.dir == "out":
            out.append("  wire %s%s;" % (("signed " if p.t.signed else "") +
                                          ("[%d:0] " % (p.t.w - 1)
                                           if not p.t.scalar else ""),
                                          p.name))
        elif p.name in clocks:
            out.append("  logic %s;" % p.name)
        elif tb.reset and p.name == tb.reset.port:
            out.append("  logic %s = 1'b%s;" % (
                p.name, "0" if tb.reset.level == "1" else "1"))
        else:
            out.append("  logic [%d:0] %s;" % (width(p.t) - 1, p.name))
    pm = ",\n".join("    .%s(%s)" % (p.name, p.name) for p in top.ports)
    out.append("  %s dut (\n%s);" % (top.name, pm))
    out += tb.extra
    # Only Icarus dumps through $dumpvars (iverilog -DFZ_DUMPVARS): in nvc
    # the call would make every signal visible under --access=auto
    out.append("`ifdef FZ_DUMPVARS")
    out.append("  initial begin")
    out.append('    if ($test$plusargs("fzvcd")) begin')
    out.append('      $dumpfile("fz.vcd");')
    out.append("      $dumpvars(0, %s);" % TB_NAME)
    out.append("    end")
    out.append("  end")
    out.append("`endif")
    for c in tb.clocks:
        # x until 1 ns, then 0: the first edge (x->0) is at a time where
        # every process waits, unlike time 0
        out.append("  initial begin #1 %s = 1'b0; #%d %s = 1'b1; "
                   "forever #%d %s = ~%s; end" %
                   (c.port, c.phase_ns - 1, c.port, c.half_ns, c.port,
                    c.port))
    if tb.reset:
        r = tb.reset
        act = r.level
        inact = "0" if act == "1" else "1"
        seq = "#%d %s = 1'b%s; #%d %s = 1'b%s;" % (
            r.assert_ns, r.port, act, r.release_ns - r.assert_ns, r.port, inact)
        if r.xz_ns:
            seq += " #%d %s = 1'b%s; #%d %s = 1'b%s;" % (
                r.xz_ns - r.release_ns, r.port, r.xz_val,
                r.xz_end_ns - r.xz_ns, r.port, r.xz_end_val)
            if r.xz_rel_ns:
                seq += " #%d %s = 1'b%s;" % (
                    r.xz_rel_ns - r.xz_end_ns, r.port, inact)
        out.append("  initial begin %s end" % seq)
    for i in tb.inputs:
        out.append("  initial begin")
        out.append("    #%d %s = %s;" % (FIRST_NS, i.port,
                                         _cv(None, i.values[0])))
        if i.mode in ("rise", "offset"):
            out.append("    @(posedge clk);")
        for c, v in enumerate(i.values[1:], 1):
            if i.mode == "fall":
                out.append("    @(negedge clk) %s <= %s;" % (i.port,
                                                             _cv(None, v)))
            elif i.mode == "rise":
                out.append("    @(posedge clk) %s <= %s;" % (i.port,
                                                             _cv(None, v)))
            else:
                out.append("    @(posedge clk) #%d %s = %s;" %
                           (i.offset_ns, i.port, _cv(None, v)))
        out.append("  end")
    if tb.observe.sampler:
        names = [p.name for p in outs]
        fmt = " ".join("%s=%%b" % n for n in names)
        out.append("  initial begin")
        out.append("    #%d;" % (P - 1))
        out.append("    for (int c = 0; c < %d; c++) begin" % tb.cycles)
        out.append('      $display("FZ S %%0d %s", c, %s);' %
                   (fmt, ", ".join(names)))
        out.append("      #%d;" % P)
        out.append("    end")
        out.append("  end")
    out.append("  initial begin")
    out.append("    #%d;" % (tb.cycles * P + 9))
    if tb.observe.final:
        for p in outs:
            out.append('    $display("FZ F %s %%b", %s);' % (p.name, p.name))
        for n in tb.dump:
            out.append('    $display("FZ F dut.%s %%b", dut.%s);' % (n, n))
    out.append('    $display("FZ END");')
    out.append("    $finish;")
    out.append("  end")
    out.append("endmodule")
    return "\n".join(out) + "\n"
