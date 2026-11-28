#
#  Copyright (C) 2026  Nick Gasson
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

"""Triage helper for SV cases: where do two configurations first differ?

    python3 -m hdlfuzz probe CASEDIR --build B --a ref --b icarus [--times T,..]

Writes a copy of the case whose testbench `$strobe`s every signal of every
module instance (hierarchical names) at the given times (default: every
nanosecond), runs both configurations and prints, for the first time with
a difference, the differing signals ordered by combinational rank (the
first one is usually the root cause: all its inputs agree).  $strobe
prints in the postponed region, so the values are those at the end of the
time step and the probe adds no race.
"""

import os
from . import casefile, caseio, run, svir


def instances(case):
    """[(path, module)] of every instance, top first ("dut" = top)."""
    mods = {m.name: m for m in case.design.modules}
    out = []

    def walk(path, m):
        out.append((path, m))
        for it in svir.walk_items(m.items):
            if isinstance(it, svir.SInst):
                walk(path + "." + it.label, mods[it.module])
    walk("dut", mods[case.design.top])
    return out


def probe_signals(case):
    """[(hier name, SSignal)] of every probe-able signal."""
    out = []
    for path, m in instances(case):
        for s in m.signals:
            if s.kind == "clk":
                continue
            if isinstance(s.t, svir.SvMem):
                for k in range(s.t.depth):
                    out.append(("%s.%s[%d]" % (path, s.name, k), s))
                continue
            out.append(("%s.%s" % (path, s.name), s))
    return out


def probe_tb(case, times):
    tb = casefile.render(case)[casefile.TB_SV]
    lines = ["  initial begin"]
    prev = 0
    for t in times:
        lines.append("    #%d;" % (t - prev))
        prev = t
        for name, _ in probe_signals(case):
            lines.append('    $strobe("FZ P %d %s %%b", %s);' %
                         (t, name, name))
    lines.append("  end")
    i = tb.rindex("endmodule")
    return tb[:i] + "\n".join(lines) + "\n" + tb[i:]


def parse_probe(text):
    out = {}
    for line in text.splitlines():
        p = line.split()
        if len(p) == 5 and p[0] == "FZ" and p[1] == "P":
            out[(int(p[2]), p[3])] = p[4].lower()
    return out


def probe(tools, casedir, a, b, work, times=None):
    case = casefile.load_case(casedir)
    if times is None:
        end = case.tb.cycles * case.tb.period_ns + 9
        times = list(range(0, end))
    d = os.path.join(work, "probe-src")
    os.makedirs(d, exist_ok=True)
    files = casefile.render(case)
    files[casefile.TB_SV] = probe_tb(case, times)
    for n, txt in files.items():
        with open(os.path.join(d, n), "w") as f:
            f.write(txt)
    c = caseio.load_case(d)
    res = run.run_case(tools, c, [a, b], os.path.join(work, "probe-run"))
    for k in (a, b):
        with open(os.path.join(work, "probe-%s.log" % k), "w") as f:
            f.write(res[k].text)
    pa, pb = parse_probe(res[a].text), parse_probe(res[b].text)
    facts = dict(probe_signals(case))
    diffs = {}
    for k in sorted(set(pa) | set(pb)):
        if pa.get(k) != pb.get(k):
            diffs.setdefault(k[0], []).append(k[1])
    report = ["%s=%s %s=%s, %d probe values" % (a, res[a].outcome, b,
                                                res[b].outcome, len(pa))]
    if not diffs:
        report.append("no difference at the probed times")
        return report
    t = min(diffs)
    report.append("first difference at %d ns (%d times differ in all)" %
                  (t, len(diffs)))
    names = sorted(diffs[t], key=lambda n: (facts[n].kind not in
                                            ("in", "reg"), facts[n].rank, n))
    for n in names:
        s = facts[n]
        report.append("  %-24s %-5s rank %-4d %s=%s %s=%s" % (
            n, s.kind, s.rank, a, pa.get((t, n)), b, pb.get((t, n))))
    return report


# ------------------------------------------------------------ isolation

def _subexprs(e, out):
    """Expression nodes below e, children before parents."""
    for f in ("base", "idx", "start", "a", "b", "c"):
        x = getattr(e, f, None)
        if x is not None and not isinstance(x, (int, str)) and \
           hasattr(x, "KIND") and x.KIND.startswith("sv_"):
            _subexprs(x, out)
    for p in getattr(e, "parts", None) or []:
        _subexprs(p, out)
    out.append(e)
    return out


def _stmt_exprs(ss, out):
    for s in ss:
        if isinstance(s, svir.SAsg):
            for f in ("idx", "start"):
                x = getattr(s.target, f, None)
                if x is not None and not isinstance(x, int):
                    _subexprs(x, out)
            _subexprs(s.value, out)
        elif isinstance(s, svir.SIf):
            _subexprs(s.cond, out)
            _stmt_exprs(s.then, out)
            _stmt_exprs(s.els or [], out)
        elif isinstance(s, svir.SCase):
            _subexprs(s.sel, out)
            for it in s.items:
                _stmt_exprs(it.body, out)
            _stmt_exprs(s.default or [], out)
    return out


def driver(m, name):
    for it in svir.walk_items(m.items):
        if isinstance(it, (svir.SAssign, svir.SComb, svir.SFF)) and \
           name in svir.item_rw(it)[1]:
            return it
    return None


def _blocking(ss):
    out = []
    for s in ss:
        s = svir.SAsg(s.target, s.value, False) if isinstance(s, svir.SAsg) \
            else s
        if isinstance(s, svir.SIf):
            s = svir.SIf(s.cond, _blocking(s.then),
                         _blocking(s.els) if s.els else None)
        elif isinstance(s, svir.SCase):
            s = svir.SCase(s.kind, s.qual, s.sel,
                           [svir.SItem(i.labels, _blocking(i.body))
                            for i in s.items],
                           _blocking(s.default) if s.default is not None
                           else None)
        out.append(s)
    return out


def ff_as_comb(it):
    """One execution of a flip-flop body as a combinational block (NBAs
    made blocking, the reset branch kept), for isolation with the values
    just before the clock edge."""
    body = it.body
    if it.reset:
        r = svir.SRef(svir.SvT(1), it.reset.signal)
        cond = r if it.reset.level == "1" else svir.SUn(svir.SvT(1), "!", r)
        body = [svir.SIf(cond, it.reset.body, it.body)]
    return svir.SComb(it.label, False, it.locals, _blocking(body))


def isolate_source(case, path, signal, values):
    """A stand-alone module that evaluates the combinational driver of
    `signal` (in the instance at `path`) from the probed values of the
    names it reads, and displays the result and every subexpression
    (self-determined).  values: name -> bit string.  Returns (text,
    [subexpression texts]) or (None, reason)."""
    from . import emit_sv
    m = dict(instances(case))[path]
    it = driver(m, signal)
    if it is None:
        return None, "no combinational driver of %s" % signal
    ff = isinstance(it, svir.SFF)
    if ff:
        it = ff_as_comb(it)
    reads, writes = svir.item_rw(it)
    sig = {s.name: s for s in m.signals}
    if ff:
        reads |= writes          # partial writes keep the old value
    out = ["module iso;"]
    for td in m.typedefs:
        f = " ".join("%s %s;" % (emit_sv.vdecl(x.t), x.name)
                     for x in td.fields)
        out.append("  typedef struct packed { %s } %s;" % (f, td.name))
    for lp in m.lparams:
        out.append("  localparam int %s = %d;" % (lp.name, lp.value))
    for r in sorted(reads):
        if r not in sig:
            continue
        if isinstance(sig[r].t, svir.SvMem):
            mt = sig[r].t
            vs = [values.get("%s[%d]" % (r, k)) for k in range(mt.depth)]
            if None in vs:
                return None, "no probe value of memory %s" % r
            out.append("  %s %s [0:%d] = '{%s};" % (
                emit_sv.vdecl(mt.elem), r, mt.depth - 1,
                ", ".join("%d'b%s" % (len(v), v) for v in vs)))
            continue
        v = values.get(r)
        if v is None:
            return None, "no probe value of %s" % r
        out.append("  %s %s = %d'b%s;" % (emit_sv.vdecl(sig[r].t), r,
                                          len(v), v))
    for w in sorted(writes - reads):
        out.append("  %s %s;" % (emit_sv.vdecl(sig[w].t), w))
    out += emit_sv.item(m, it)
    locs = {l.name for l in getattr(it, "locals", [])}
    exprs = []
    if isinstance(it, svir.SAssign):
        _subexprs(it.value, exprs)
    else:
        _stmt_exprs(it.body, exprs)
    texts = []
    for e in exprs:
        if svir.expr_reads(e) & locs:
            continue
        t = emit_sv.expr(e)
        if t not in texts and not isinstance(e, (svir.SConst, svir.SRef,
                                                 svir.SIdx)):
            texts.append(t)
    out.append("  initial begin")
    out.append("    #1;")
    for w in sorted(writes):
        out.append('    $display("ISO W %s %%b", %s);' % (w, w))
    for k, t in enumerate(texts):
        out.append('    $display("ISO E%d %%b", %s);' % (k, t))
    out.append("    $finish;")
    out.append("  end")
    out.append("endmodule")
    return "\n".join(out) + "\n", texts


def isolate(tools, casedir, a, b, work, path, signal, time):
    """Run isolate_source in configs a and b with the values a's probe
    saw at `time`; print the written values and the differing
    subexpressions (smallest first)."""
    case = casefile.load_case(casedir)
    with open(os.path.join(work, "probe-%s.log" % a)) as f:
        pv = parse_probe(f.read())
    pre = path + "."
    m = dict(instances(case)).get(path)
    if m is not None and isinstance(driver(m, signal), svir.SFF):
        time -= 1                # a flip-flop: the values before the edge
    values = {n[len(pre):]: v for (t, n), v in pv.items()
              if t == time and n.startswith(pre) and "." not in
              n[len(pre):]}
    if not values:
        return ["no probe values at %d ns (run the probe with --times "
                "%d first)" % (time, time)]
    text, texts = isolate_source(case, path, signal, values)
    if text is None:
        return [texts]
    d = os.path.join(work, "iso-src")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "iso.sv"), "w") as f:
        f.write(text)
    with open(os.path.join(d, "case.json"), "w") as f:
        f.write('{"format": 1, "run": {"lang": "sv", "files": ["iso.sv"], '
                '"top": "iso", "stop_time_ns": 100}}\n')
    c = caseio.load_case(d)
    res = run.run_case(tools, c, [a, b], os.path.join(work, "iso-run"))

    def vals(r):
        out = {}
        for line in r.text.splitlines():
            p = line.split()
            if len(p) >= 3 and p[0] == "ISO":
                out[" ".join(p[1:-1])] = p[-1]
        return out
    va, vb = vals(res[a]), vals(res[b])
    rep = ["isolated in %s (%s=%s %s=%s)" % (d, a, res[a].outcome, b,
                                             res[b].outcome)]
    for k in sorted(set(va) | set(vb), key=lambda k: (not k.startswith("W"),
                                                      k)):
        if va.get(k) != vb.get(k):
            if k.startswith("E"):
                txt = texts[int(k[1:])]
                rep.append("  %s=%s %s=%s  %s" % (a, va.get(k), b,
                                                  vb.get(k), txt[:300]))
            else:
                rep.append("  %s: %s=%s %s=%s" % (k, a, va.get(k), b,
                                                  vb.get(k)))
    return rep
