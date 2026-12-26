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


"""Runner and comparison of the mixed-language tier M1 (gen_mx).

Configurations:

  mx_ref       the mixed design, --rtl-islands=off
  mx_default   the mixed design, default engines
  mx_fast      the mixed design, --sv-engine=fast
  or_ref       the SystemVerilog oracle, --rtl-islands=off (the reference)
  or_default   the oracle, default engines
  or_icarus    the oracle in Icarus Verilog (a check of the oracle)

Every mx_* and or_default trace is compared with or_ref sample by sample
(module, time, probe) after mapping both forms to one std_logic letter
(letter()).  or_icarus against or_ref is the oracle check: a difference
there is a Verilog bug of one simulator or a generator ambiguity.  With
a baseline build (Tools.baseline) the mx_* configurations (or
Tools.baseline_configs) also run on it and the current trace must equal
the baseline's ("<cfg>-vs-base.<cfg>").

Signatures: l1-trace/<cfg>-vs-<ref>/<lang>.<role>/<expected>-<got>, one
per distinct (language of the probed module, probe role, expected letter,
letter seen); roles are the port modes in / out / inout and the signal
kinds bus / onet (a net bound to a child's out port) / reg / cmb / stim.
l1-trace/.../missing-samples when a run printed fewer samples, l0-* for
outcomes (signatures.single_difference) and l0-outcome/<cfg>-vs-<ref>.
"""

import json
import os
import re
import shutil
import time

from . import campaign, run
from .signatures import Difference, single_difference

MX_CONFIGS = {
    "mx_ref": ("mixed", ("--rtl-islands=off",), ("rtl_islands",)),
    "mx_default": ("mixed", (), ()),
    "mx_fast": ("mixed", ("--sv-engine=fast",), ("sv_engine",)),
    "mx_core": ("mixed", ("--sv-engine=core",), ("sv_engine",)),
    "or_ref": ("oracle", ("--rtl-islands=off",), ("rtl_islands",)),
    "or_default": ("oracle", (), ()),
    "or_icarus": ("icarus", (), ()),
    "or_ghdl": ("ghdl", (), ()),
}
DEFAULT_MX = ("mx_ref", "mx_default", "mx_fast", "or_ref", "or_icarus")
DEFAULT_M2 = ("mx_ref", "mx_default", "mx_fast", "mx_core", "or_ref", "or_ghdl")
ORACLE = "or_ref"
BASE_DEFAULT = ("mx_ref", "mx_default", "mx_fast")

FZS_RE = re.compile(r'^FZS (\d+) (\w+)((?: \S+)*)\s*$', re.M)
FZM_RE = re.compile(r'^FZM (\d+) (\w+)((?: \S+)*)\s*$', re.M)
STD_LETTERS = "UX01ZWLH-"


def letter(tok):
    """One std_logic letter for a VHDL character or a Verilog %v value.
    Strong 0/1/x -> 0/1/X, a weaker 0/1 -> L/H, HiZ -> Z, a weaker x -> W.
    nvc prints Hi0/Hi1 (no strength) for a net collapsed onto a variable
    with a declaration initializer: read as the strong value."""
    if len(tok) == 1:
        return tok.upper() if tok.upper() in STD_LETTERS else "?"
    if tok == "HiZ":
        return "Z"
    if len(tok) != 3:
        return "?"
    s, v = tok[:2], tok[2].upper()
    if v not in "01X":
        return "?"
    if s in ("St", "Su", "Hi"):
        return v
    if s in ("Pu", "La", "We", "Me", "Sm"):
        return {"0": "L", "1": "H", "X": "W"}[v]
    return "?"


def parse_trace(text):
    """{module: {time_ps: "letters"}} and the number of Hi0/Hi1 tokens."""
    tr, hi = {}, 0
    for m in FZS_RE.finditer(text):
        toks = m.group(3).split()
        hi += sum(1 for t in toks if t in ("Hi0", "Hi1"))
        tr.setdefault(m.group(2), {})[int(m.group(1))] = \
            "".join(letter(t) for t in toks)
    return tr, hi


def parse_trace_m2(text):
    """{module: {time_ps: [canonical_tok, ...]}} for FZM traces."""
    tr = {}
    for m in FZM_RE.finditer(text):
        toks = [t.upper() for t in m.group(3).split()]
        tr.setdefault(m.group(2), {})[int(m.group(1))] = toks
    return tr


def probe_info(meta):
    return {mod: probes for mod, probes in meta.get("probes", [])}


def compare_traces_m2(res, ref, meta, cfg, refname, limit=200):
    """Token-by-token comparison for M2 (FZM) traces."""
    info = probe_info(meta)
    ta = parse_trace_m2(res.text)
    tb = parse_trace_m2(ref.text)
    out = {}
    missing = False
    end = meta.get("end_ps")
    for mod, probes in info.items():
        sa, sb = ta.get(mod, {}), tb.get(mod, {})
        times = sorted(set(sa) | set(sb))
        for t in times:
            if end is not None and t > end:
                continue
            a, b = sa.get(t), sb.get(t)
            if a is None or b is None or len(a) != len(b):
                missing = True
                continue
            for i, (x, y) in enumerate(zip(a, b)):
                if x == y:
                    continue
                sig, _, role, lang = probes[i] if i < len(probes) else \
                    ("?", 0, "?", "?")
                tlabel = "t0" if t <= 10 else "run"
                key = ("%s.%s" % (lang, role), tlabel)
                if key not in out:
                    d = Difference("L1", "trace", cfg, refname, key[0],
                                   key[1])
                    d.detail = "first at %d ps %s.%s (%s): %s expected %s" % (
                        t, mod, sig, role, x, y)
                    out[key] = d
                    if len(out) >= limit:
                        break
    diffs = list(out.values())
    if missing:
        d = Difference("L1", "trace", cfg, refname, "missing-samples")
        d.detail = "sample lines differ in number"
        diffs.append(d)
    return diffs


def compare_traces(res, ref, meta, cfg, refname, limit=200, alt=None):
    """Differences of trace res against trace ref (lists of Difference;
    detail of the first one of each signature).  alt: a second oracle
    (Icarus); a difference where alt shows the value of res (so the two
    oracles disagree and alt sides with res) gets the hint "disputed"
    (counted apart: the oracle check or_icarus-vs-or_ref shows the
    cause).  Icarus alone does not dispute: its strengths across ports
    are not reliable either."""
    info = probe_info(meta)
    ta, _ = parse_trace(res.text)
    tb, _ = parse_trace(ref.text)
    tc = parse_trace(alt.text)[0] if alt is not None else None
    out = {}
    missing = False
    end = meta.get("end_ps")
    for mod, probes in info.items():
        sa, sb = ta.get(mod, {}), tb.get(mod, {})
        times = sorted(set(sa) | set(sb))
        for t in times:
            if end is not None and t > end:
                continue
            a, b = sa.get(t), sb.get(t)
            if a is None or b is None or len(a) != len(b):
                missing = True
                continue
            for i, (x, y) in enumerate(zip(a, b)):
                if x == y:
                    continue
                sig, bit, role, lang = probes[i] if i < len(probes) else \
                    ("?", 0, "?", "?")
                disputed = False
                if tc is not None:
                    c = tc.get(mod, {}).get(t)
                    disputed = c is not None and len(c) == len(b) and \
                        c[i] == x
                key = ("%s.%s" % (lang, role), "%s-%s" % (y, x), disputed)
                if key not in out:
                    d = Difference("L1", "trace", cfg, refname, key[0],
                                   key[1])
                    if disputed:
                        d.hint = "disputed"
                    d.detail = "first at %d ps %s.%s(%d): %s expected %s" % (
                        t, mod, sig, bit, x, y)
                    out[key] = d
                    if len(out) >= limit:
                        break
    diffs = list(out.values())
    if missing:
        d = Difference("L1", "trace", cfg, refname, "missing-samples")
        d.detail = "sample lines differ in number"
        diffs.append(d)
    return diffs


# ------------------------------------------------------------- running

def _files(case, which):
    names = case.meta["files"] if which == "mixed" else \
        case.meta["oracle_files"]
    return [os.path.join(case.dir, n) for n in names]


def stage_vmem():
    """Address-space cap of one simulator stage: HDLFUZZ_STAGE_VMEM, default
    4G (an M1 case needs well under 1G; a runaway build once grew a 2G slot
    into the kernel OOM killer and lost the whole worker)."""
    return run.parse_size(os.environ.get("HDLFUZZ_STAGE_VMEM", "4G"))


def run_cfg(tools, case, name, workdir):
    """Run one configuration of an M1 case with tools.build."""
    which, elab, needs = MX_CONFIGS[name]
    res = run.RunResult(name)
    if which == "icarus":
        return run_icarus(tools, case, name, workdir)
    if which == "ghdl":
        return run_ghdl(tools, case, name, workdir)
    caps = run.probe_build(tools.build, run.worker_env(tools))
    missing = [c for c in needs if not caps.get(c)]
    if missing:
        res.available, res.outcome = False, "unsupported"
        res.text = "build lacks " + ",".join(missing)
        return res
    d = os.path.join(workdir, name)
    os.makedirs(d, exist_ok=True)
    env = run.worker_env(tools)
    base = [tools.build.bin, "-L" + tools.build.lib, "--std=2008",
            "--work=work"]
    t0 = time.monotonic()
    vm = stage_vmem()
    rc, text, to, _ = run.call(base + ["-a"] + _files(case, which), d, env,
                               tools.timeout, vm)
    stage = "analyse"
    if rc == 0 and not to:
        rc, text, to, _ = run.call(base + ["-e"] + list(elab) + [case.top],
                                   d, env, tools.timeout, vm)
        stage = "elab"
    if rc == 0 and not to:
        rc, text, to, _ = run.call(
            base + ["-r", "--stop-time=" + case.stop_time,
                    "--stop-delta=%d" % run.STOP_DELTA] +
            list(tools.nvc_run_args) + [case.top], d, env, tools.timeout,
            vm)
        stage = "run"
    res.stage, res.rc, res.text = stage, rc, text
    res.wall = time.monotonic() - t0
    if stage != "run":
        res.outcome = run._stage_fail(rc, text, to)
    else:
        res.outcome = run.finished(case, run.classify(rc, text, to), text)
    return res


def run_icarus(tools, case, name, workdir):
    res = run.RunResult(name)
    if not tools.iverilog:
        res.available, res.outcome, res.text = False, "unsupported", \
            "no icarus"
        return res
    d = os.path.join(workdir, name)
    os.makedirs(d, exist_ok=True)
    env = run.worker_env(tools)
    vvp = os.path.join(os.path.dirname(tools.iverilog), "vvp")
    rc, text, to, w = run.call([tools.iverilog, "-g2012", "-o", "sim.vvp"] +
                               _files(case, "oracle"), d, env, tools.timeout)
    if rc != 0 or to:
        # an Icarus limitation is not a finding: the check is dropped
        res.stage, res.rc, res.text, res.available = "analyse", rc, text, \
            False
        res.outcome = run._stage_fail(rc, text, to)
        return res
    rc, text, to, w = run.call([vvp, "-n", "sim.vvp"], d, env,
                               tools.timeout)
    res.stage, res.rc, res.text, res.wall = "run", rc, text, w
    res.outcome = run.finished(case, run.classify(rc, text, to), text)
    return res


def run_ghdl(tools, case, name, workdir):
    res = run.RunResult(name)
    if not tools.ghdl:
        res.available, res.outcome, res.text = False, "unsupported", \
            "no ghdl"
        return res
    d = os.path.join(workdir, name)
    os.makedirs(d, exist_ok=True)
    env = run.worker_env(tools)
    t0 = time.monotonic()
    vm = stage_vmem()
    rc, text, to, _ = run.call(
        [tools.ghdl, "-a", "--std=08", "--workdir=" + d] +
        _files(case, "oracle"), d, env, tools.timeout, vm)
    stage = "analyse"
    if rc == 0 and not to:
        rc, text, to, _ = run.call(
            [tools.ghdl, "-e", "--std=08", "--workdir=" + d,
             "-o", os.path.join(d, "sim"), case.top],
            d, env, tools.timeout, vm)
        stage = "elab"
    if rc == 0 and not to:
        rc, text, to, _ = run.call(
            [os.path.join(d, "sim"), "--stop-time=" + case.stop_time],
            d, env, tools.timeout, vm)
        stage = "run"
    res.stage, res.rc, res.text = stage, rc, text
    res.wall = time.monotonic() - t0
    if stage != "run":
        res.outcome = run._stage_fail(rc, text, to)
    else:
        res.outcome = run.finished(case, run.classify(rc, text, to), text)
    return res


def config_names(names, tier="M1"):
    defaults = DEFAULT_M2 if tier == "M2" else DEFAULT_MX
    names = [n for n in (names or defaults) if n in MX_CONFIGS]
    if ORACLE not in names:
        names.append(ORACLE)
    return names


def run_case(tools, case, names=None, workdir=None):
    names = config_names(names, case.meta.get("tier", "M1"))
    workdir = workdir or os.path.join(tools.cache_root or ".",
                                      "case-" + case.name)
    os.makedirs(workdir, exist_ok=True)
    out = {}
    for n in names:
        out[n] = run_cfg(tools, case, n, workdir)
    base = getattr(tools, "baseline", None)
    if base is not None:
        bnames = [n for n in (getattr(tools, "baseline_configs", None) or
                              BASE_DEFAULT) if n in names]
        for n in bnames:
            r = run_cfg(base, case, n, os.path.join(workdir, "base"))
            r.config = "base." + n
            r.text = run.rebase_text(r.text, tools.baseline, tools)
            out["base." + n] = r
    return out


# ----------------------------------------------------------- verdict

def _ok(r):
    return r is not None and r.available and r.outcome == "ok"


def compare_case(results, meta):
    """A compare.Verdict for the results of run_case."""
    from .compare import Verdict
    v = Verdict()
    is_m2 = meta.get("sample_prefix") == "FZM" or meta.get("tier") == "M2"
    for name, r in results.items():
        if not r.available:
            v.notes.append("%s unavailable: %s" % (name, r.outcome))
            continue
        d = single_difference(r)
        if d:
            v.diffs.append(d)
        if not is_m2:
            _, hi = parse_trace(r.text)
            if hi:
                v.info["%s.hi_strength_tokens" % name] = hi
    ref = results.get(ORACLE)
    refname = ORACLE
    ext_orc = "or_ghdl" if is_m2 else "or_icarus"
    if not _ok(ref) and _ok(results.get(ext_orc)):
        ref, refname = results[ext_orc], ext_orc
        v.notes.append("reference is %s (or_ref: %s)" %
                       (ext_orc, results[ORACLE].outcome))
    for name, r in results.items():
        if name.startswith("base.") or name == refname or not r.available:
            continue
        if ref is None or not ref.available:
            continue
        if r.outcome != ref.outcome:
            v.diffs.append(Difference("L0", "outcome", name, refname, "",
                                      "%s-%s" % (r.outcome, ref.outcome)))
            continue
        if not _ok(r):
            continue
        if is_m2:
            v.diffs += compare_traces_m2(r, ref, meta, name, refname)
        else:
            alt = results.get("or_icarus")
            if name == "or_icarus" or refname != ORACLE or not _ok(alt):
                alt = None
            v.diffs += compare_traces(r, ref, meta, name, refname, alt=alt)
    for name, b in results.items():
        if not name.startswith("base.") or not b.available:
            continue
        cur = results.get(name[5:])
        if cur is None or not cur.available:
            continue
        if cur.outcome != b.outcome:
            v.diffs.append(Difference("L0", "outcome", cur.config, name, "",
                                      "%s-%s" % (cur.outcome, b.outcome)))
            continue
        if _ok(cur):
            if is_m2:
                v.diffs += compare_traces_m2(cur, b, meta, cur.config, name)
            else:
                v.diffs += compare_traces(cur, b, meta, cur.config, name)
    if "vecfb" in meta.get("features", ()):
        # a known hang (gen_mx.vector_feedback): outcome differences of
        # the mixed design get a hint, trace differences stay as they are
        for d in v.diffs:
            if d.level == "L0" and d.cfg.startswith("mx_") and not d.hint:
                d.hint = "vecfb"
    return v


def run_one(tools, case, names, out, worker_dir, tier="", seed=None,
            confirm=True, **_):
    """campaign.run_one for an M1 case: run, compare, confirm once."""
    t0 = time.time()
    wd = os.path.join(worker_dir, "case-" + case.name)
    results = run_case(tools, case, names, wd)
    verdict = compare_case(results, case.meta)
    sigs = verdict.signatures(group=False)
    reproduced = None
    if confirm and sigs:
        res2 = run_case(tools, case, names, wd + "-again")
        again = set(compare_case(res2, case.meta).signatures(group=False))
        reproduced = bool(set(sigs) & again)
        verdict.notes.append("reproduced" if reproduced else
                             "not reproduced: " + ",".join(sorted(again)))
        sigs = [s for s in sigs if s in again] or sigs
        shutil.rmtree(wd + "-again", ignore_errors=True)
    rec = {
        "case": case.name, "seed": seed, "tier": tier, "lang": case.lang,
        "outcomes": {k: r.outcome for k, r in results.items()},
        "walls": {k: round(r.wall, 3) for k, r in results.items()},
        "signatures": sigs, "configs": verdict.configs(),
        "primary": verdict.primary() if sigs else "",
        "blame": "", "notes": verdict.notes, "info": verdict.info,
        "details": {d.signature(): d.detail for d in verdict.diffs},
        "reproduced": reproduced, "size": case.source_size(),
        "time": round(time.time() - t0, 3),
    }
    if sigs:
        keep(out, case, results, verdict, rec)
    shutil.rmtree(wd, ignore_errors=True)
    return rec


def keep(out, case, results, verdict, rec):
    bdir = os.path.join(out, "fail", campaign.slug(rec["primary"] or
                                                   "unknown"))
    if not campaign.make_room(bdir, rec["size"]):
        return
    d = os.path.join(bdir, case.name)
    os.makedirs(d, exist_ok=True)
    for n in os.listdir(case.dir):
        p = os.path.join(case.dir, n)
        if os.path.isfile(p):
            shutil.copy(p, d)
    for name, r in results.items():
        with open(os.path.join(d, name + ".log"), "w") as f:
            f.write("outcome=%s stage=%s rc=%d\n%s" % (r.outcome, r.stage,
                                                       r.rc, r.text))
    with open(os.path.join(d, "verdict.json"), "w") as f:
        json.dump({"signatures": verdict.signatures(), "size": rec["size"],
                   "notes": verdict.notes, "info": verdict.info,
                   "diffs": [vars(x) for x in verdict.diffs]}, f, indent=1,
                  sort_keys=True)
