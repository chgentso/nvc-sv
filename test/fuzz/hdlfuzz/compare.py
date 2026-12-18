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


"""Comparison levels L0, L1, L3 (plan section 5.1) and the verdict of a case.

    L0  outcome class (ok, failure, crash, timeout, ...)
    L1  nvc text with time+delta (N1: records inside one time+delta group are
        sorted, unless the build orders reports itself) and the VCD (canonical
        hash: order inside one #time block is free)
    L2  cross tool report records, time but no delta (nvc vs GHDL)
    L3  cross tool VCD: per name, last value at every time, 9 values reduced

Every normalisation is a named rule recorded on the Difference.
"""

import os
import re
from collections import Counter
from dataclasses import dataclass, field
from typing import Dict, List, Optional

from . import access as accessmod
from . import vcd as vcdmod
from .signatures import Difference, mask, mask_report, single_difference

RULE_N1 = "N1-sort-within-delta"
RULE_VCD_ORDER = "vcd-order-within-time"
RULE_9VAL = "x-9val-reduce"
RULE_NAMES = "x-common-names-only"
RULE_METAVALUE = "x-drop-metavalue-warnings"
RULE_PROC = "x-drop-process-line"
RULE_FINISH = "x-drop-finish-note"
RULE_NODELTA = "x-reports-without-delta"
RULE_CUT = "x-cut-at-early-end"
RULE_IEEE = "x-ieee-warnings-apart"
# SV cross-tool rules (tier S1)
RULE_FZ_ONLY = "x-sv-fz-lines-only"
RULE_T0_MON = "x-sv-drop-t0-monitor"
RULE_FROM_FIRST = "x-sv-from-first-input"
SV_START_NS = 2          # svir.FIRST_NS: first input application
RULE_LAST = "x-sv-monitor-last-per-time"
RULE_2STATE = "x-sv-2state-mask"
RULE_CLEAN_FROM = "x-sv-after-reset"
RULE_ORDER_TIME = "B-sv-order-within-time"
RULE_SV_STEP = "sv-per-time-step"
RULE_SV_DELTA = "B-sv-delta"
RULE_PORT_GLITCH = "B-sv-port-glitch"

# Probe configurations (run.PROBE_CONFIGS): compared with their own
# reference run, which has the same late-observer plug-in
PROBE_REF = "pref"
PROBE_NAMES = frozenset(("pref", "pdefault", "pnospec", "pnofast", "psvsim"))
# Probe configurations under reduced visibility (run.PROBE_ACCESS_CONFIGS):
# late requests by name, compared with "paref" by access.compare_probe_access
PROBE_ACCESS_REF = "paref"
PROBE_ACCESS_NAMES = frozenset(("paref", "padefault", "paauto", "pafull",
                                "pafile", "pasvauto", "pasvfull", "pasvfile"))
PROBE_ACCESS_ACCESS = {"paauto": "auto", "pasvauto": "auto",
                       "pafull": "full", "pasvfull": "full",
                       "pafile": "file", "pasvfile": "file"}

UNIT_FS = {"fs": 1, "ps": 10**3, "ns": 10**6, "us": 10**9, "ms": 10**12,
           "sec": 10**15, "s": 10**15}

NVC_REC = re.compile(r'^\*\* (\w+): (\d+(?:\.\d+)?)\s?([a-z]+)(?:\+(\d+))?: '
                     r'(.*)$')
GHDL_REC = re.compile(r'^(?:\S+?:\d+:\d+:)?@(\d+(?:\.\d+)?)\s?([a-z]+)'
                      r'(?:\+\+(\d+))?:\((?:assertion |report )?(\w+)\): '
                      r'(.*)$')


@dataclass(frozen=True)
class Rec:
    sev: str
    time: str            # as printed, e.g. "10ns"
    delta: int
    msg: str             # first line plus continuation lines


def time_fs(num, unit):
    return int(float(num) * UNIT_FS.get(unit, 1))


PROC_LINE = re.compile(r'^\s+Process :')
# Informational: printed only by a run that dumps a waveform (the "svsim"
# configurations run without one), so it says nothing about the simulation
WAVE_SKIP_NOTE = re.compile(r'^\*\* Note: not dumped to the waveform')
_DIAG_LINE = re.compile(r'^\s*\d+\s*\|')
_NOTE_INDENT = re.compile(r'^\s+= (?=\w)')
_SRC_LINE = re.compile(r'^\s*(?:> |\||\d+\s*\|)')


def parse_nvc(text, drop_process=False, drop_source=False):
    """Items of nvc output in order: Rec for '** Sev: time+delta: msg' blocks
    (with indented continuation lines), plain strings for the rest."""
    items, cur = [], None
    for line in text.splitlines():
        m = NVC_REC.match(line)
        if m:
            if cur:
                items.append(_mk(cur))
            cur = [m.group(1).lower(), m.group(2) + m.group(3),
                   int(m.group(4) or 0), [m.group(5)]]
        elif cur is not None and (line[:1] in (" ", "\t") or
                                  _DIAG_LINE.match(line)):
            # a fused process is named differently in the trace
            if drop_process and PROC_LINE.match(line):
                continue
            if drop_source and _SRC_LINE.match(line):
                continue
            # the indent of a note follows the width of the line number
            # of the source line: a design of 1000 lines or more has one
            # more space (baked.sv against dut.sv)
            cur[3].append(_NOTE_INDENT.sub("     = ", line.rstrip()))
        else:
            if cur:
                items.append(_mk(cur))
                cur = None
            if line.strip() and not WAVE_SKIP_NOTE.match(line):
                items.append(line.rstrip())
    if cur:
        items.append(_mk(cur))
    return [it for it in items if not _is_glitch_cap_note(it)]


# The SV islands log the intermediate values of a register written by
# non-blocking assignments (cap 8 per time step) and say so when more
# arrive: a note about an engine limit on zero-width glitches, which SV
# only needs equal per time step, not a report of the design.
GLITCH_CAP_NOTE = re.compile(r'was assigned more than \d+ different values '
                             r'by non-blocking assignments in one time step')


def _is_glitch_cap_note(it):
    return isinstance(it, Rec) and it.sev == "warning" and \
        GLITCH_CAP_NOTE.search(it.msg.split("\n", 1)[0]) is not None


def _mk(c):
    return Rec(c[0], c[1], c[2], "\n".join(c[3]))


def n1_sort(items):
    """Sort Recs inside runs of equal (time, delta); other lines break runs."""
    out, run, key = [], [], None

    def flush():
        out.extend(sorted(run, key=lambda r: (r.sev, r.msg)))
        run.clear()

    for it in items:
        if isinstance(it, Rec):
            k = (it.time, it.delta)
            if k != key:
                flush()
                key = k
            run.append(it)
        else:
            flush()
            key = None
            out.append(it)
    flush()
    return out


def parse_ghdl(text):
    """GHDL report lines as (time_fs, severity, message)."""
    out = []
    for line in text.splitlines():
        m = GHDL_REC.match(line.strip())
        if m:
            out.append((time_fs(m.group(1), m.group(2)), m.group(4).lower(),
                        m.group(5)))
    return out


def nvc_records(items):
    return [(time_fs(*re.match(r'([\d.]+)([a-z]+)', r.time).groups()),
             r.sev, r.msg.split("\n")[0])
            for r in items if isinstance(r, Rec)]


# ------------------------------------------------------------ L1 reports

def _item_shape(it):
    if isinstance(it, Rec):
        return "%s:%s" % (it.sev, mask_report(it.msg.split("\n")[0]))
    return "plain:" + mask_report(it)


def diff_items(a, b):
    """First difference between item lists a (config) and b (reference):
    (kind, shape, detail) or None."""
    n = min(len(a), len(b))
    i = next((k for k in range(n) if a[k] != b[k]), None)
    if i is None:
        if len(a) == len(b):
            return None
        if len(a) > len(b):
            return ("extra-record", _item_shape(a[n]),
                    "config has extra record: %s" % _short(a[n]))
        return ("missing-record", _item_shape(b[n]),
                "config lacks record: %s" % _short(b[n]))
    x, y = a[i], b[i]
    if a[i + 1:] == b[i:]:
        return ("extra-record", _item_shape(x),
                "extra record #%d: %s" % (i, _short(x)))
    if a[i:] == b[i + 1:]:
        return ("missing-record", _item_shape(y),
                "missing record #%d: %s" % (i, _short(y)))
    if isinstance(x, Rec) and isinstance(y, Rec):
        if x.sev == y.sev and x.msg == y.msg:
            if x.time == y.time:
                kind = "delta-shift"
            else:
                kind = "time-shift"
        else:
            kind = "text-change"
        return (kind, _item_shape(y),
                "record #%d: config %s vs ref %s" % (i, _short(x), _short(y)))
    return ("text-change", _item_shape(y),
            "record #%d: config %s vs ref %s" % (i, _short(x), _short(y)))


def _short(it):
    if isinstance(it, Rec):
        return "%s+%d %s %s" % (it.time, it.delta, it.sev,
                                it.msg.split("\n")[0][:60])
    return it[:60]


IEEE_WARN = re.compile(r'^[A-Z][A-Z_0-9]*\.".*?": |metavalue detected')


def is_ieee_warning(it):
    """A warning raised inside an IEEE package function (metavalue and
    similar): its count and place follow how often a process is evaluated,
    which is a different question from the values and reports of the
    design, so it is compared apart (L1 'ieee')."""
    return isinstance(it, Rec) and it.sev == "warning" and \
        bool(IEEE_WARN.search(it.msg.split("\n")[0]))


def compare_reports(res_a, res_b, stable=False, ieee=False, nodelta=False):
    """L1 report text of config a against reference b.  The IEEE package
    warnings are left out here; ieee=True compares only those.  nodelta:
    the delta of every record is ignored (SV, rule B-sv-delta)."""
    a = parse_nvc(res_a.text, drop_process=True)
    b = parse_nvc(res_b.text, drop_process=True)
    if nodelta:
        a = [Rec(x.sev, x.time, 0, x.msg) if isinstance(x, Rec) else x
             for x in a]
        b = [Rec(x.sev, x.time, 0, x.msg) if isinstance(x, Rec) else x
             for x in b]
    a = [x for x in a if is_ieee_warning(x) == ieee]
    b = [x for x in b if is_ieee_warning(x) == ieee]
    rules = [RULE_PROC, RULE_IEEE]
    if not stable:
        a, b = n1_sort(a), n1_sort(b)
        rules.append(RULE_N1)
    d = diff_items(a, b)
    if d is None:
        return None
    return Difference("L1", "ieee" if ieee else "report", res_a.config,
                      res_b.config, d[0], d[1], d[2], rules)


# -------------------------------------------------------------- VCD diffs

def _width_class(w):
    return "scalar" if w <= 1 else ("vec" if w <= 64 else "wide")


def _classify_seq(a, b):
    """Kind of the first difference between event lists a and b, and the
    index of it."""
    n = min(len(a), len(b))
    i = next((k for k in range(n) if a[k] != b[k]), n)
    if len(a) < len(b):
        kind = "missing-event"
    elif len(a) > len(b):
        kind = "extra-event"
    elif a[i][1] == b[i][1]:
        kind = "time-shift"
    else:
        kind = "value"
    return kind, i


def _position(a, b, i, kind):
    ta = a[i][0] if i < len(a) else None
    tb = b[i][0] if i < len(b) else None
    t = min(x for x in (ta, tb) if x is not None)
    if t == 0:
        return "t0", t
    if kind in ("missing-event", "extra-event") and \
       {x[0] for x in a} == {x[0] for x in b}:
        return "within-time", t        # glitch count differs, same timestamps
    return "later", t


def diff_event_maps(ea, eb, widths, level, cfg, ref, series=None):
    """First difference between two name -> events maps (common names only
    when series is given, all names otherwise)."""
    names = sorted(set(ea) | set(eb))
    best = None
    for n in names:
        if n not in ea or n not in eb:
            if series is None:
                cand = (-1, n, "extra-signal" if n in ea else "missing-signal",
                        "", "signal %s only in %s" % (n, "config" if n in ea
                                                      else "ref"))
                if best is None or cand[:2] < best[:2]:
                    best = cand
            continue
        a, b = ea[n], eb[n]
        if a == b:
            continue
        kind, i = _classify_seq(a, b)
        pos, t = _position(a, b, i, kind)
        shape = "%s/%s" % (_width_class(widths.get(n, 1)), pos)
        det = "%s %s at %d (event %d): config %s vs ref %s" % (
            kind, n, t, i, a[i] if i < len(a) else "-",
            b[i] if i < len(b) else "-")
        cand = (t, n, kind, shape, det)
        if best is None or cand[:2] < best[:2]:
            best = cand
    if best is None:
        return None
    return Difference(level, "vcd", cfg, ref, best[2], best[3], best[4])


def compare_vcd_nvc(res_a, res_b):
    """L1 waveform of config a against reference b (both nvc)."""
    ha, hb = vcdmod.hashes(res_a.wave), vcdmod.hashes(res_b.wave)
    if ha[1] == hb[1]:
        return None, ha[0] == hb[0]
    va, vb = vcdmod.parse(res_a.wave), vcdmod.parse(res_b.wave)
    d = diff_event_maps(va.events, vb.events, vb.width, "L1", res_a.config,
                        res_b.config)
    if d is None:
        d = Difference("L1", "vcd", res_a.config, res_b.config, "order",
                       "other", "canonical hash differs, per-name events equal")
    d.rules.append(RULE_VCD_ORDER)
    return d, False


def _strip_top(names):
    return {n.split(".", 1)[1] if "." in n else n: n for n in names}


def common_series(va, vb):
    """name -> reduced final series for names in both VCDs (full names; if
    there is no overlap, with the top scope stripped)."""
    ka, kb = set(va.events), set(vb.events)
    if not (ka & kb):
        sa, sb = _strip_top(ka), _strip_top(kb)
        keys = set(sa) & set(sb)
        ma = {k: va.events[sa[k]] for k in keys}
        mb = {k: vb.events[sb[k]] for k in keys}
        wb = {k: vb.width.get(sb[k], 1) for k in keys}
    else:
        keys = ka & kb
        ma = {k: va.events[k] for k in keys}
        mb = {k: vb.events[k] for k in keys}
        wb = {k: vb.width.get(k, 1) for k in keys}
    fa = {k: vcdmod.final_series(v, True) for k, v in ma.items()}
    fb = {k: vcdmod.final_series(v, True) for k, v in mb.items()}
    return fa, fb, wb


def compare_vcd_cross(res_a, res_b, cut=False, start=None):
    """L3: config a (nvc) against b (other tool); returns (Difference|None,
    number of common names).  cut=True: a run ended early (fatal or failure)
    and each tool dumps a different part of the last time step, so everything
    from the earlier of the two end times on is left out of both."""
    va, vb = vcdmod.parse(res_a.wave), vcdmod.parse(res_b.wave)
    rules = []
    if cut:
        t = min(va.end_time, vb.end_time)
        va.events = vcdmod.cut_before(va.events, t)
        vb.events = vcdmod.cut_before(vb.events, t)
        rules.append(RULE_CUT)
    if start is not None:
        va.events = vcdmod.from_time(va.events, start)
        vb.events = vcdmod.from_time(vb.events, start)
        rules.append(RULE_FROM_FIRST)
    fa, fb, wb = common_series(va, vb)
    d = diff_event_maps(fa, fb, wb, "L3", res_a.config, res_b.config,
                        series=True)
    if d:
        d.rules += [RULE_9VAL, RULE_NAMES] + rules
    return d, len(fa)


# --------------------------------------------------------- L2 cross tool

def _drop_noise(recs):
    """Records that exist in one tool only: IEEE metavalue warnings (other
    wording) and nvc's note for std.env.finish."""
    return [r for r in recs if "metavalue" not in r[2].lower()
            and "ieee" not in r[2].lower() and r[2] != "FINISH called"]


def compare_reports_cross(res_nvc, res_other):
    """L2: report records (time, severity, text) of an nvc config against
    GHDL; compared as a multiset per time (no delta on the other side)."""
    a = _drop_noise(nvc_records(parse_nvc(res_nvc.text)))
    b = _drop_noise(parse_ghdl(res_other.text))
    times = sorted({r[0] for r in a} | {r[0] for r in b})
    for t in times:
        ca = Counter(r for r in a if r[0] == t)
        cb = Counter(r for r in b if r[0] == t)
        if ca == cb:
            continue
        only_a, only_b = list((ca - cb).elements()), list((cb - ca).elements())
        if only_a and only_b:
            kind, r = "text-change", only_b[0]
        elif only_a:
            kind, r = "extra-record", only_a[0]
        else:
            kind, r = "missing-record", only_b[0]
        return Difference("L2", "report", res_nvc.config, res_other.config,
                          kind, "%s:%s" % (r[1], mask_report(r[2])),
                          "at %d fs: nvc-only %s, other-only %s" % (
                              t, only_a[:1], only_b[:1]),
                          [RULE_NODELTA, RULE_METAVALUE, RULE_FINISH])
    return None


# ----------------------------------------------------------------- verdict

@dataclass
class Verdict:
    diffs: List[Difference] = field(default_factory=list)
    notes: List[str] = field(default_factory=list)
    blame: str = ""
    info: Dict[str, object] = field(default_factory=dict)

    def signatures(self, group=False):
        """Distinct signatures in order of discovery; group=True merges the
        island configurations into one name."""
        seen, out = set(), []
        for d in self.diffs:
            s = d.signature(group)
            if s not in seen:
                seen.add(s)
                out.append(s)
        return out

    def configs(self):
        """Grouped signature -> sorted list of the configs that show it."""
        m = {}
        for d in self.diffs:
            m.setdefault(d.signature(True), set()).add(d.cfg)
        return {s: sorted(c) for s, c in m.items()}

    def primary(self, group=False):
        """Signature of the first difference by priority (L0 first)."""
        order = {"L0": 0, "L1": 1, "L2": 2, "L3": 3}
        ds = sorted(self.diffs, key=lambda d: order.get(d.level, 9))
        return ds[0].signature(group) if ds else ""


def compare_case(results, ref=None, levels=("L0", "L1", "L3"),
                 report_stable=False, meta=None):
    """Compare the config results of one case against the reference config
    (nvc configs: L0, L1; GHDL and Icarus: L0, L2, L3; Verilator: L0 and
    the 2-state projection of the sampler and final lines).  meta is the
    case's run block (clean_from for the 2-state projection).  The
    reference is "ref" unless HDLFUZZ_REF names another config (the
    --2state configs)."""
    if ref is None:
        ref = os.environ.get("HDLFUZZ_REF") or "ref"
    meta = meta or {}
    v = Verdict()
    for name, res in results.items():
        if res.config == "sdf_records" and res.available and \
           res.outcome == "ok":
            d = records_difference(res)
            if d:
                v.diffs.append(d)
    r = results.get(ref)
    if r is None and not ((PROBE_NAMES | PROBE_ACCESS_NAMES) & set(results)):
        v.notes.append("no reference result")
        return v
    # level 0 findings of single configs (class C: legal code must not
    # crash, hang or be rejected); a tool that merely cannot take the case
    # (GHDL) is a note
    for name, res in results.items():
        if not res.available:
            v.notes.append("%s unavailable: %s" % (name, res.outcome))
            continue
        d = svsim_engine_difference(res)
        if d is None:
            d = single_difference(res)
        if d:
            v.diffs.append(d)
        if res.svsim_run:
            v.info["%s.svsim_bodies" % name] = res.svsim_bodies
        if res.core_run:
            # the core engine falls back to the islands for a design it
            # cannot take: not a finding, but the run proves nothing
            v.info["%s.core_regions" % name] = res.core_regions
            if res.outcome == "ok" and res.engine != "core":
                v.notes.append("%s: no region ran in the core engine" % name)
    for name, res in results.items():
        if name.startswith("base."):
            # baseline build: compared with the same configuration of the
            # build under test ("<cfg>-vs-base.<cfg>")
            cur = results.get(name[5:])
            if res.available and cur is not None and cur.available:
                _nvc_pair(v, res, cur, levels, report_stable, meta)
            continue
        if name == ref or not res.available:
            continue
        if res.config == "sdf_records":
            continue
        if res.config == "ghdl":
            if r is not None:
                _cross(v, r, res, levels)
            continue
        # a probe configuration has its own reference run (same plug-in)
        if name in PROBE_ACCESS_NAMES:
            paref = results.get(PROBE_ACCESS_REF)
            if name != PROBE_ACCESS_REF and paref is not None and \
               paref.available:
                _probe_access_pair(v, paref, res, meta)
            continue
        if name in PROBE_NAMES:
            pref = results.get(PROBE_REF)
            if name != PROBE_REF and pref is not None and pref.available:
                _nvc_pair(v, pref, res, levels, report_stable, meta)
            continue
        if r is None:
            continue
        if res.config in ("icarus", "verilator"):
            _cross_sv(v, r, res, levels, meta)
            continue
        _nvc_pair(v, r, res, levels, report_stable, meta)
    _blame(v, results, ref)
    return v


def record_blocks(text):
    """{instance line: record lines}: the order of instances is free, that
    of the records of an instance is the file order.  The library prefix of
    the names is not compared."""
    text = re.sub(r"\b\w+\.fz_tb\.", "W.fz_tb.", text)
    out, cur = {}, None
    for line in text.splitlines():
        if line.startswith("I "):
            cur = line
            out[cur] = []
        elif cur is not None and line.strip():
            out[cur].append(line)
    return out


def records_difference(res):
    """The annotation records of an SDF run against the generator's gold
    records (tiers S1D, S1E, S1C)"""
    got, gold = record_blocks(res.text), record_blocks(res.gold)
    bad = [k for k in sorted(set(got) | set(gold))
           if got.get(k) != gold.get(k)]
    if not bad:
        return None
    k = bad[0]
    a, b = got.get(k) or [], gold.get(k) or []
    first = next((x for x in range(max(len(a), len(b)))
                  if (a[x] if x < len(a) else None) !=
                  (b[x] if x < len(b) else None)), 0)
    kind = (b[first] if first < len(b) else a[first])[:1]
    d = Difference("L0", "sdf-records", res.config, "", "mismatch",
                   "missing" if k not in got else
                   "extra" if k not in gold else "record-" + kind,
                   "%d of %d instances differ; %s: got %r, expected %r" % (
                       len(bad), len(gold), k,
                       a[first] if first < len(a) else None,
                       b[first] if first < len(b) else None))
    return d


STRICT_RE = re.compile(r'NVC_SVSIM_STRICT: [^\n]*\(([^)\n]*)\)')


def svsim_engine_difference(res):
    """An svsim configuration must have run svsim (run.Config.svsim): a
    design-wide fallback to the RTL islands is refused by the build
    (NVC_SVSIM_STRICT, class C "svsim-fallback"), and a run in which no body
    was taken by the engine proves nothing about it ("svsim-not-used", the
    per-body reasons are the shape).  A run that failed for another reason
    is judged by its outcome."""
    if not res.svsim_run:
        return None
    m = STRICT_RE.search(res.text)
    if m:
        return Difference("L0", "svsim-fallback", res.config, "", "",
                          mask(m.group(1)), res.text.strip()[:200])
    if res.outcome in ("ok", "failure") and res.engine != "svsim":
        why = ",".join(sorted(set(res.svsim_fallbacks))) or "no engine line"
        return Difference("L0", "svsim-not-used", res.config, "", "",
                          mask(why), "no body ran svsim: " + why)
    return None


def _bad(res):
    return res.outcome in ("crash", "timeout", "unsupported", "reject",
                           "deltalimit", "incomplete") or \
        bool(res.svsim_run and STRICT_RE.search(res.text))


def _nvc_pair(v, ref, res, levels, stable, meta=None):
    if _bad(ref) or _bad(res):
        return
    n0 = len(v.diffs)
    _nvc_pair_diffs(v, ref, res, levels, stable, meta)
    meta = meta or {}
    new = [d for d in v.diffs[n0:] if d.level == "L1" and
           "within-time" not in d.kind]
    if new and meta.get("lang") == "sv" and meta.get("port_glitch") and \
       port_glitch_explained(res, ref):
        # an `always @*` woken by a glitch across a port in the reference
        # only (class B): one kind for every difference it explains
        for d in new:
            d.detail = "%s (%s)" % (d.kind, d.detail)
            d.kind = "port-glitch-within-time"
            d.shape = ""
            d.rules.append(RULE_PORT_GLITCH)


def _nvc_pair_diffs(v, ref, res, levels, stable, meta=None):
    if "L0" in levels and res.outcome != ref.outcome:
        v.diffs.append(Difference(
            "L0", "outcome", res.config, ref.config, "",
            "%s-%s" % (res.outcome, ref.outcome),
            "outcome %s vs ref %s" % (res.outcome, ref.outcome)))
        return
    if "L1" in levels:
        found = False
        sv = (meta or {}).get("lang") == "sv"
        for ieee in (False, True):
            d = compare_reports(res, ref, stable, ieee)
            if d and sv:
                # islands must equal the reference per time step: a
                # difference which is not one is class B (below), else
                # name the first time step that differs
                d2 = compare_reports_sv(res, ref, ieee, meta)
                if d2 is not None and not ieee and \
                   d2.kind in ("extra-record", "missing-record"):
                    # a report repeated a different number of times in a
                    # time step, explained by a monitor glitch (class B)
                    k = sv_within_time(res, ref)
                    if k and "reports-within-time" in k:
                        d2.kind = k
                        d2.shape = ""
                if d2 is not None:
                    v.diffs.append(d2)
                    found = True
                    continue
            if d and d.kind == "delta-shift" and sv:
                # SV islands evaluate a time step in fewer deltas: the delta
                # of a report (deferred unique/priority violations,
                # $finish) is not an LRM value
                d2 = compare_reports(res, ref, stable, ieee, nodelta=True)
                if d2 is None:
                    d.kind = "delta-within-time"
                    d.rules.append(RULE_SV_DELTA)
                else:
                    d = d2
                    d.rules.append(RULE_SV_DELTA)
            if d and sv and "within-time" not in d.kind:
                # equal per time step: the order of records inside a time
                # step or a change and change back of a monitor differs
                k = sv_within_time(res, ref) if not ieee else None
                d.kind = k or "order-within-time"
                d.rules += [RULE_ORDER_TIME, RULE_SV_STEP]
            if d:
                v.diffs.append(d)
                found = True
        if not found and not stable:
            # equal after N1: record whether the order inside a delta cycle
            # also agrees (class B information, not a finding)
            v.info["%s.reports_strict_equal" % res.config] = all(
                compare_reports(res, ref, True, i) is None
                for i in (False, True))
        if res.wave and ref.wave:
            d, strict_eq = compare_vcd_nvc(res, ref)
            v.info["%s.vcd_strict_equal" % res.config] = strict_eq
            if d and (meta or {}).get("lang") == "sv" and \
               vcd_end_of_step_equal(res, ref):
                d.kind = "glitch-within-time"
                d.shape = ""
                d.rules.append(RULE_ORDER_TIME)
            if d:
                v.diffs.append(d)
        elif res.config not in PROBE_NAMES:
            v.notes.append("%s: no waveform to compare" % res.config)


def _x_covered(v, r):
    """v equals r, or v is r with some bits replaced by x (None: the
    initial all-x value of a variable that has had no event)."""
    if r is None:
        return v is None or set(v.lower()) <= {"x"}
    if v is None:
        return True
    v, r = v.lower(), r.lower()
    return len(v) == len(r) and all(a == b or a == "x" for a, b in zip(v, r))


def _series_x_covered(sa, sb):
    """Per-time series [(time, value)] of a run (sa) and its reference
    (sb): at every change of either, the run's value is x-covered by the
    reference's."""
    times = sorted({t for t, _ in sa} | {t for t, _ in sb})
    ia = ib = 0
    va = vb = None
    for t in times:
        while ia < len(sa) and sa[ia][0] <= t:
            va = sa[ia][1]
            ia += 1
        while ib < len(sb) and sb[ib][0] <= t:
            vb = sb[ib][1]
            ib += 1
        if not _x_covered(va, vb):
            return False
    return True


def port_glitch_explained(res, ref):
    """Class B check of an nvc SV run against its reference in a case with
    an `always @*` that a glitch across a port may or may not wake
    (svir.port_glitch_readers, LRM 4.7, 4.9.1, 23.3.3): the run differs
    only by x where the reference has a value (the reader had not run yet,
    so its outputs and what they feed kept their initial x), in every
    sampler, final, monitor and waveform value; the reports, the end marker
    and the late-observer lines are the same."""
    a, b = fz_lines(res.text), fz_lines(ref.text)
    if [x for x in a if x[0] == "END"] != [x for x in b if x[0] == "END"]:
        return False
    if _report_steps(res) != _report_steps(ref):
        return False
    sa, sb = _samples(a), _samples(b)
    if set(sa) != set(sb):
        return False
    for k in sa:
        if set(sa[k]) != set(sb[k]) or \
           not all(_x_covered(sa[k][f], sb[k][f]) for f in sa[k]):
            return False
    ea, eb = sv_monitor_events(a), sv_monitor_events(b)
    for n in set(ea) | set(eb):
        if not _series_x_covered(vcdmod.final_series(ea.get(n, [])),
                                 vcdmod.final_series(eb.get(n, []))):
            return False
    if res.wave and ref.wave:
        va, vb = vcdmod.parse(res.wave), vcdmod.parse(ref.wave)
        if set(va.events) != set(vb.events):
            return False
        for n in va.events:
            if not _series_x_covered(vcdmod.final_series(va.events[n]),
                                     vcdmod.final_series(vb.events[n])):
                return False
    return True


def _probe_access_pair(v, ref, res, meta):
    """Late requests by name: a value equal to the reference run's or the
    not-visible error, hidden consistently (access.compare_probe_access)."""
    if _bad(ref) or _bad(res):
        return
    if res.outcome != ref.outcome:
        v.diffs.append(Difference(
            "L0", "outcome", res.config, ref.config, "",
            "%s-%s" % (res.outcome, ref.outcome),
            "outcome %s vs ref %s" % (res.outcome, ref.outcome)))
        return
    meta = meta or {}
    d = accessmod.compare_probe_access(
        res.text, ref.text, res.config, ref.config,
        PROBE_ACCESS_ACCESS.get(res.config, ""), meta.get("observed", ()),
        # the case's access specifications are given to the run only by
        # the --access-file configurations
        accessmod.parse_specs(meta.get("access", ()))
        if PROBE_ACCESS_ACCESS.get(res.config, "") == "file" else (),
        meta.get("lang") == "sv")
    if d:
        v.diffs.append(d)
    hid = accessmod.hidden_names(accessmod.parse_probe(res.text))
    v.info["%s.hidden_names" % res.config] = len(hid)


def _ended_early(a, b):
    """True if either run stopped with a failure instead of the end marker."""
    return a.outcome == "failure" or b.outcome == "failure"


def _cross(v, ref, g, levels):
    if _bad(ref) or _bad(g):
        return
    if "L0" in levels and g.outcome != ref.outcome:
        v.diffs.append(Difference(
            "L0", "outcome", g.config, ref.config, "",
            "%s-%s" % (g.outcome, ref.outcome),
            "outcome %s vs ref %s" % (g.outcome, ref.outcome)))
        return
    if "L2" in levels or "L3" in levels:
        d = compare_reports_cross(ref, g)
        if d:
            d.cfg, d.ref = g.config, ref.config
            v.diffs.append(d)
    if "L3" in levels and ref.wave and g.wave:
        d, ncommon = compare_vcd_cross(ref, g, _ended_early(ref, g))
        v.info["ghdl.common_names"] = ncommon
        if ncommon == 0:
            v.notes.append("L3: no common names with ghdl (rule gap)")
        if d:
            d.cfg, d.ref = g.config, ref.config
            v.diffs.append(d)


def _blame(v, results, ref):
    """Majority rule: islands differ from ref; whom does GHDL (Icarus for
    SV) side with?"""
    if ref not in results:
        return
    isl = [d for d in v.diffs if d.ref == ref and
           not d.cfg.startswith("base.") and
           d.cfg not in ("ghdl", "icarus", "verilator")
           and d.level in ("L1", "L0")]
    g = results.get("ghdl") or results.get("icarus")
    if not isl:
        return
    if g is None or not g.available or not g.wave:
        v.blame = "islands"
        return
    other = results.get(isl[0].cfg)
    if other is None or not other.wave:
        v.blame = "islands"
        return
    st = SV_START_NS * UNIT_FS["ns"] if g.config == "icarus" else None
    d_ref, _ = compare_vcd_cross(results[ref], g,
                                 _ended_early(results[ref], g), st)
    d_oth, _ = compare_vcd_cross(other, g, _ended_early(other, g), st)
    if d_ref is None and d_oth is not None:
        v.blame = "islands"
    elif d_ref is not None and d_oth is None:
        v.blame = "reference-path"
    elif d_ref is None and d_oth is None:
        v.blame = "no-witness"         # L3 cannot see delta-level differences
    else:
        v.blame = "unknown"


# ------------------------------------------------- SV cross tool (tier S1)

FZ_LINE = re.compile(r"^FZ (M|S|F|END)\b ?(.*)$")


def fz_lines(text):
    """Observer lines of an SV run, in order: (kind, payload)."""
    out = []
    for line in text.splitlines():
        m = FZ_LINE.match(line.strip())
        if m:
            out.append((m.group(1), m.group(2).strip()))
    return out


def sv_monitor_events(lines):
    """name -> [(time, value)] of the monitor lines, in order."""
    ev = {}
    for kind, p in lines:
        if kind != "M":
            continue
        parts = p.split()
        if len(parts) != 3 or not parts[0].isdigit():
            continue
        ev.setdefault(parts[1], []).append((int(parts[0]),
                                             parts[2].lower()))
    return ev


def _t0_value(ev, start):
    v = [x for t, x in ev if t < start]
    return v[-1] if v else None


def sv_monitor_series(ev_a, ev_b, start=SV_START_NS):
    """Per-signal series of two tools: the last value per time,
    consecutive equal values merged, time 0 left out.  The LRM fixes
    neither whether an `always @(s)` monitor sees an event at time 0 (it
    may start after it) nor how many changes inside one time step it sees;
    it fixes the value at the end of each time step.  A tool that printed
    nothing at time 0 starts from the other tool's time-0 value, so a
    change and change back after time 0 is not a difference."""
    out_a, out_b = {}, {}
    for n in set(ev_a) | set(ev_b):
        ea, eb = ev_a.get(n, []), ev_b.get(n, [])
        init = _t0_value(ea, start)
        if init is None:
            init = _t0_value(eb, start)
        for ev, out in ((ea, out_a), (eb, out_b)):
            seq = ([(0, init)] if init is not None else []) + \
                [e for e in ev if e[0] >= start]
            ser = [e for e in vcdmod.final_series(seq) if e[0] > 0]
            if ser:
                out[n] = ser
        # an all-x first value is the initial value of a 4-state variable,
        # an all-z one that of a net, when the other run printed nothing at
        # or before that time: a monitor only prints on an event, so the
        # unchanged initial value shows up in one run only if that run saw a
        # glitch (a transient, then the initial value again: the order of
        # the updates of a vector in a ripple decides whether a reader sees
        # it, LRM 4.7)
        for a, b in ((out_a, out_b), (out_b, out_a)):
            if n in a and set(a[n][0][1].lower()) in ({"x"}, {"z"}) and \
               (n not in b or b[n][0][0] > a[n][0][0]):
                del a[n][0]
                if not a[n]:
                    del a[n]
    return out_a, out_b


def _samples(lines):
    """('S', cycle) / ('F', name) -> {field: value}."""
    out = {}
    for kind, p in lines:
        if kind == "S":
            parts = p.split()
            out[("S", int(parts[0]))] = dict(x.split("=", 1)
                                              for x in parts[1:] if "=" in x)
        elif kind == "F":
            parts = p.split()
            if len(parts) == 2:
                out[("F", parts[0])] = {parts[0]: parts[1]}
    return out


def mask_2state(ref_v, other_v):
    """Both values with the bit positions where the 4-state reference has
    x or z removed (a 2-state tool has 0 or a random value there)."""
    keep = [i for i, c in enumerate(ref_v.lower()) if c not in "xz"]
    if len(ref_v) != len(other_v):
        return ref_v, other_v
    return ("".join(ref_v[i] for i in keep),
            "".join(other_v[i] for i in keep))


def _wclass(v):
    return _width_class(len(v))


def compare_fz(res_nvc, res_other, two_state=False, clean_from=0):
    """L2 of an SV case: sampler and final lines value by value; monitors
    as per-signal series (not for a 2-state tool).  Returns a Difference
    or None."""
    a, b = fz_lines(res_nvc.text), fz_lines(res_other.text)
    rules = [RULE_FZ_ONLY]
    sa, sb = _samples(a), _samples(b)
    if two_state:
        rules += [RULE_2STATE, RULE_CLEAN_FROM]
    keys = sorted(set(sa) | set(sb), key=lambda k: (k[0], str(k[1]).zfill(9)))
    for k in keys:
        if two_state and k[0] == "S" and k[1] < clean_from:
            continue
        if k not in sa or k not in sb:
            kind = "missing-record" if k not in sb else "extra-record"
            return Difference("L2", "fz", res_other.config, res_nvc.config,
                              kind, k[0].lower(),
                              "%s %s only in %s" % (k[0], k[1],
                                                    "nvc" if k in sa
                                                    else "other"), rules)
        for f in sorted(set(sa[k]) | set(sb[k])):
            x, y = sa[k].get(f, "-"), sb[k].get(f, "-")
            if two_state:
                x, y = mask_2state(x, y)
            if x.lower() != y.lower():
                what = "sample" if k[0] == "S" else "final"
                return Difference(
                    "L2", "fz", res_other.config, res_nvc.config,
                    "value", "%s/%s" % (what, _wclass(x)),
                    "%s %s %s: nvc %s other %s" % (k[0], k[1], f, x, y),
                    rules)
    if not two_state:
        ma, mb = sv_monitor_series(sv_monitor_events(a),
                                   sv_monitor_events(b))
        widths = {n: len(e[0][1]) for n, e in list(ma.items()) +
                  list(mb.items()) if e}
        d = diff_event_maps(mb, ma, widths, "L2", res_other.config,
                            res_nvc.config)
        if d:
            d.what = "monitor"
            d.rules = rules + [RULE_T0_MON, RULE_LAST]
            return d
    end_a = any(k == "END" for k, _ in a)
    end_b = any(k == "END" for k, _ in b)
    if end_a != end_b:
        return Difference("L2", "fz", res_other.config, res_nvc.config,
                          "missing-record" if end_a else "extra-record",
                          "end", "end marker in one tool only", rules)
    return None


def _cross_sv(v, ref, o, levels, meta):
    if _bad(ref) or _bad(o):
        return
    if "L0" in levels and o.outcome != ref.outcome:
        v.diffs.append(Difference(
            "L0", "outcome", o.config, ref.config, "",
            "%s-%s" % (o.outcome, ref.outcome),
            "outcome %s vs ref %s" % (o.outcome, ref.outcome)))
        return
    two = o.config == "verilator"
    d = compare_fz(ref, o, two, int(meta.get("clean_from", 0)))
    if d:
        v.diffs.append(d)
    if "L3" in levels and not two and ref.wave and o.wave:
        d, ncommon = compare_vcd_cross(ref, o, _ended_early(ref, o),
                                       SV_START_NS * UNIT_FS["ns"])
        v.info["%s.common_names" % o.config] = ncommon
        if ncommon == 0:
            v.notes.append("L3: no common names with %s" % o.config)
        if d:
            d.cfg, d.ref = o.config, ref.config
            v.diffs.append(d)


def sv_order_only(res_a, res_b):
    """True if two nvc SV outputs differ only in the order of lines inside
    one time step (monitor and sampler lines carry their time; a class B
    question for the island contract, not an LRM violation)."""
    def key(text):
        groups, cur, t = [], [], None
        for line in text.splitlines():
            m = re.match(r"^FZ M (\d+) ", line)
            tt = int(m.group(1)) if m else t
            if tt != t and cur:
                groups.append(sorted(cur))
                cur = []
            t = tt
            cur.append(line)
        groups.append(sorted(cur))
        return groups
    return key(res_a.text) == key(res_b.text)


def sv_within_time(res_a, res_b):
    """Class B check of two nvc SV outputs that differ: "order-within-time"
    if only the order of lines inside one time step differs,
    "glitch-within-time" if in addition monitors show a different number
    of changes inside a time step but every sampler, final and end-of-step
    monitor value agrees and the reports are the same in every time step
    (the LRM leaves both open in SV: process order in the active region,
    LRM 4.6/4.7, and the 2026-11-29 per-time-step rule),
    "reports-within-time" if the reports differ only in how often they
    repeat inside a time step, else None."""
    if sv_order_only(res_a, res_b):
        return "order-within-time"
    a, b = fz_lines(res_a.text), fz_lines(res_b.text)
    if _samples(a) != _samples(b):
        return None
    if [x for x in a if x[0] == "END"] != [x for x in b if x[0] == "END"]:
        return None
    # time 0 folded into the start value (an always @(s) monitor may start
    # after the time-0 event, LRM 9.2.2.2 / 4.7)
    sa, sb = sv_monitor_series(sv_monitor_events(a), sv_monitor_events(b),
                               start=1)
    if sa != sb:
        return None
    # late-observer probe lines (P ...): value-change callbacks may differ
    # by zero-width glitches only, every other probe line must agree
    pg = probe_glitch_only(res_a.text, res_b.text)
    if pg is None:
        return None
    # non-FZ lines (warnings, $finish note): the same reports in every time
    # step, in any order and in any delta cycle (per-time-step equivalence)
    ra, rb = _report_steps(res_a, True), _report_steps(res_b, True)
    extra = monitor_extra_lines(a, b) or pg == "extra"
    if ra == rb:
        return "extra-glitch-within-time" if extra else "glitch-within-time"
    r = reports_glitch_explained(ra, rb, a, b)
    if r:
        return ("extra-" if extra or r == "extra" else "") + \
            "reports-within-time"
    return None


VIOLATION_RE = re.compile(r'\b(?:unique0?|priority) \w+ violation\b')
TIME_RE = re.compile(r'^(\d+(?:\.\d+)?)\s?([a-z]+)$')


def _monitor_steps(la, lb):
    """(signal, time) -> (raw values of la, raw values of lb) of the monitor
    lines (time 0 left out: a monitor may start after the time-0 event)."""
    ea, eb = sv_monitor_events(la), sv_monitor_events(lb)
    steps = {}
    for n in set(ea) | set(eb):
        for ev, k in ((ea.get(n, []), 0), (eb.get(n, []), 1)):
            for t, val in ev:
                if t > 0:
                    steps.setdefault((n, t), ([], []))[k].append(val)
    return steps, bool(eb)


def monitor_glitch_times(la, lb):
    """Times (ns) of the time steps in which two runs show different raw
    monitor lines for some signal (a glitch that one run saw and the other
    did not), or None when the reference has no monitors at all (sparse
    observer profile: there is no evidence either way)."""
    steps, monitors = _monitor_steps(la, lb)
    if not monitors:
        return None
    return {t for (n, t), (x, y) in steps.items() if x != y}


def _subsequence(x, y):
    it = iter(y)
    return all(v in it for v in x)


def monitor_extra_lines(la, lb):
    """True if the run under test (la) shows monitor lines in some time
    step that the reference (lb) does not, i.e. its lines are not a
    subsequence of the reference's: the LRM-conformant difference is a
    glitch that vanishes, an extra activation of an `always @(s)` monitor
    is a glitch the reference did not have (still zero-width, but not the
    vanishing the contract names, so it gets its own kind)."""
    steps, _ = _monitor_steps(la, lb)
    return any(not _subsequence(x, y) for x, y in steps.values())


def reports_glitch_explained(ra, rb, la, lb):
    """Do two nvc SV runs differ in the violation reports only because of
    zero-width glitches (a report that repeats a different number of times,
    or is made in one run only, by the evaluation of a case statement that a
    transient value triggered)?  Only the unique and
    priority violation reports qualify (the report is made by every
    evaluation of the case statement, also by one at a transient input
    value); every other report must repeat equally often, and after time 0
    the monitors must show a glitch in that time step (a different raw line
    sequence for some signal; with no monitors, the sparse observer
    profile, there is no witness and the repeat is accepted).  Time 0 is
    exempt: the order of the initial evaluations is not defined (LRM
    9.2.2.2.2).  Returns "vanish" (the run under test repeats no more
    often than the reference), "extra" (it repeats more often somewhere) or
    None.  ra and rb are Counters of _report_steps."""
    glitch = monitor_glitch_times(la, lb)
    out = "vanish"
    for key in set(ra) | set(rb):
        n, m = ra.get(key, 0), rb.get(key, 0)
        if n == m:
            continue
        time, sev, msg = key
        if sev != "warning" or not VIOLATION_RE.search(msg):
            return None
        tm = TIME_RE.match(time)
        t = time_fs(*tm.groups()) // UNIT_FS["ns"] if tm else -1
        if t == 0:
            continue
        if glitch is not None and t not in glitch:
            return None
        if n > m:
            out = "extra"
    return out


def _report_steps(res, no_probe=False):
    """Multiset of (time, severity, message) of the reports of a run and
    of its other plain lines, without FZ lines (and with no_probe without
    the probe's P lines), delta cycles and order.  Timed FZ R report lines
    are keyed by (time_ns, 'display', msg)."""
    c = Counter()
    for it in parse_nvc(res.text, drop_process=True):
        if isinstance(it, Rec):
            c[(it.time, it.sev, it.msg)] += 1
        elif FZ_REP.match(it):
            m = FZ_REP.match(it)
            c[(m.group(1) + "ns", "display", m.group(2))] += 1
        elif not it.startswith("FZ ") and \
                not (no_probe and it.startswith("P ")):
            c[("", "", it)] += 1
    return c


PROBE_LINE_RE = re.compile(r'^P (\d+)(?:\+\d+)? (\S+) (\S+)(?: (\S+))?')


def _probe_cb_steps(lines):
    """(signal, time) -> set of the values of the value-change callbacks
    of the probe in that time step (the probe sorts the callbacks of a
    time step, so their order, and with it the last value, is lost)."""
    steps = {}
    for line in lines:
        m = PROBE_LINE_RE.match(line)
        if m and m.group(2) == "cb" and m.group(4):
            steps.setdefault((m.group(3), int(m.group(1))), set()).add(
                m.group(4))
    return steps


def probe_glitch_only(ta, tb):
    """Late-observer probe logs (P lines) of an SV run (ta) and its
    reference (tb): "same" if the P lines are equal or there are none,
    "vanish" if they differ only in value-change callbacks of the
    reference that the run does not have (zero-width glitches that vanish
    under the per-time-step rule; a change it misses shows in the reads,
    which must all agree), "extra" if the run has callbacks in addition
    whose values the reference reports in the same time step, else None
    (a callback value the reference never reported in that step)."""
    pa = [l for l in ta.splitlines() if l.startswith("P ")]
    pb = [l for l in tb.splitlines() if l.startswith("P ")]
    if pa == pb:
        return "same"
    def is_cb(line):
        m = PROBE_LINE_RE.match(line)
        return m is not None and m.group(2) == "cb"
    def other(ps):
        return [l for l in ps if not l.startswith("P digest ")
                and not is_cb(l)]
    if other(pa) != other(pb):
        return None
    sa, sb = _probe_cb_steps(pa), _probe_cb_steps(pb)
    if any(not v <= sb.get(k, set()) for k, v in sa.items()):
        return None
    ca = Counter(l for l in pa if is_cb(l))
    cb = Counter(l for l in pb if is_cb(l))
    return "extra" if any(n > cb[k] for k, n in ca.items()) else "vanish"


FZ_MON = re.compile(r"^FZ M (\d+) ")
FZ_REP = re.compile(r"^FZ R (\d+) (.*)$")


def _sv_steps(text, ieee, drop_source=False):
    """Items of an SV run split by time step: {time_fs: Counter of report
    records (severity, message)}, the monitor lines and the other lines in
    order (sampler, final and end lines, which carry no time).  Timed
    $display report lines ('FZ R <ns> <msg>') join the per-step multiset
    under severity 'display'."""
    recs, untimed = {}, []
    for it in parse_nvc(text, drop_process=True, drop_source=drop_source):
        if isinstance(it, Rec):
            if is_ieee_warning(it) != ieee:
                continue
            t = time_fs(*re.match(r'([\d.]+)([a-z]+)', it.time).groups())
            recs.setdefault(t, Counter())[(it.sev, it.msg)] += 1
        elif not ieee:
            m = FZ_REP.match(it)
            if m:
                t = int(m.group(1)) * UNIT_FS["ns"]
                recs.setdefault(t, Counter())[("display", m.group(2))] += 1
            elif not FZ_MON.match(it):
                untimed.append(it)
    return recs, untimed


def compare_reports_sv(res_a, res_b, ieee=False, meta=None):
    """L1 report text of SV config a against reference b, per time step
    (rule sv-per-time-step): islands must equal the reference in the
    report records of each time step, in any order and delta, in the value
    of each monitored signal at the end of each time step (a change and
    change back inside one step may vanish) and in the sampler, final and
    end lines.  Returns a Difference naming the first time step that
    differs, or None."""
    drop_src = (res_a.config == "bk_ref" or res_b.config == "bk_ref")
    ra, ua = _sv_steps(res_a.text, ieee, drop_source=drop_src)
    rb, ub = _sv_steps(res_b.text, ieee, drop_source=drop_src)
    rules = [RULE_PROC, RULE_IEEE, RULE_SV_STEP, RULE_SV_DELTA,
             RULE_ORDER_TIME]
    what = "ieee" if ieee else "report"

    def rec(sev_msg):
        return Rec(sev_msg[0], "", 0, sev_msg[1])

    def unmatched(steps, other, t):
        # (sev, msg) left over at time t after matching the other side
        return steps.get(t, Counter()) - other.get(t, Counter())

    for t in sorted(set(ra) | set(rb)):
        only_a, only_b = unmatched(ra, rb, t), unmatched(rb, ra, t)
        if not only_a and not only_b:
            continue
        if only_a and only_b:
            x, y = sorted(only_a)[0], sorted(only_b)[0]
            return Difference("L1", what, res_a.config, res_b.config,
                              "text-change", _item_shape(rec(y)),
                              "at %dfs: config %s vs ref %s"
                              % (t, x[1][:60], y[1][:60]), rules)
        side, other, extra = (only_a, rb, True) if only_a \
            else (only_b, ra, False)
        x = sorted(side)[0]
        moved = [u for u in sorted(set(ra) | set(rb)) if u != t
                 and (unmatched(rb, ra, u) if extra
                      else unmatched(ra, rb, u))[x] > 0]
        if moved:
            kind = "time-shift"
        else:
            kind = "extra-record" if extra else "missing-record"
        return Difference("L1", what, res_a.config, res_b.config, kind,
                          _item_shape(rec(x)),
                          "at %dfs: %s %s%s" % (
                              t, "config has" if extra else "config lacks",
                              x[1][:60], " (at %dfs in the other)" % moved[0]
                              if moved else ""), rules)

    if ieee:
        return None

    fa, fb = fz_lines(res_a.text), fz_lines(res_b.text)
    ea, eb = sv_monitor_events(fa), sv_monitor_events(fb)
    two = res_a.config.endswith(("2s", "2sn"))
    bits = set((meta or {}).get("bit_monitors", ()))
    for n in set(ea) | set(eb):
        # a monitor which printed nothing at time 0 in either run starts
        # from the initial value of a 4-state variable, so a change and
        # change back inside a later step is not a difference
        a, b = ea.get(n, []), eb.get(n, [])
        if any(t < 1 for t, _ in a + b):
            continue
        w = len((a or b)[0][1])
        # a --2state net starts at 0, or at the value its processes computed
        # before time 0 (the SV engine gives no event for it, an island
        # shows the settled value after a glitch of its inputs): the first
        # event of a run that equals what the other keeps is that value
        # (the nets of the test bench are wires: z until driven)
        inits = ["x" * w, "z" * w]
        if n in bits:
            # a bit variable starts at 0 and never holds x: the first
            # event of a run that keeps 0 (a glitch, or an x that the
            # conversion turned into the unchanged 0) is no change
            inits.append("0" * w)
        if two:
            inits += ["0" * w] + [v for ev in (a, b) for _, v in ev[:1]]
        for iv in inits:
            sa1, sb1 = sv_monitor_series({n: [(0, iv)] + a},
                                         {n: [(0, iv)] + b}, start=1)
            if sa1 == sb1:
                break
        ea[n], eb[n] = [(0, iv)] + a, [(0, iv)] + b
    sa, sb = sv_monitor_series(ea, eb, start=1)
    if sa != sb:
        widths = {n: len(e[0][1]) for n, e in list(sa.items()) +
                  list(sb.items()) if e}
        d = diff_event_maps(sa, sb, widths, "L1", res_a.config, res_b.config)
        d.what = "monitor"
        d.rules = rules + [RULE_T0_MON, RULE_LAST]
        return d

    d = diff_items(ua, ub)
    if d is None:
        return None
    return Difference("L1", what, res_a.config, res_b.config, d[0], d[1],
                      d[2], rules)


def vcd_end_of_step_equal(res_a, res_b):
    """The two waveforms agree on the last value of every signal at every
    time (they may differ in changes inside one time step)."""
    va, vb = vcdmod.parse(res_a.wave), vcdmod.parse(res_b.wave)
    if set(va.events) != set(vb.events):
        return False
    return all(vcdmod.final_series(va.events[n]) ==
               vcdmod.final_series(vb.events[n]) for n in va.events)
