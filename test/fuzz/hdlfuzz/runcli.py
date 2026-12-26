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


"""Command line of the runner lane:

  python3 -m hdlfuzz.runcli run CASE... --build DIR [--configs a,b] [--ghdl P]
  python3 -m hdlfuzz.runcli campaign --build DIR --out DIR (--cases DIR...|
                            --seeds A..B --tier V1) [--workers 2] [--dry-run]
  python3 -m hdlfuzz.runcli buckets OUT

`run` is a development tool (one job, no scope): start it under the lane's
slot script.  `campaign` starts its workers under one capped scope each;
without the owner's go (HDLFUZZ_ALLOW_CAMPAIGN=1) it refuses more than 20
cases.  `worker` is internal.
"""

import argparse
import json
import os
import shutil
import sys

from . import campaign, caseio, compare, run


def find_cases(paths):
    """A path is a case dir (has sources) or a folder of case dirs."""
    out = []
    for p in paths:
        p = os.path.abspath(p)
        if any(n.endswith(caseio.VHDL_EXT + caseio.SV_EXT)
               for n in os.listdir(p)):
            out.append(p)
        else:
            out += [os.path.join(p, n) for n in sorted(os.listdir(p))
                    if os.path.isdir(os.path.join(p, n))]
    return out


def generate_case(seed, tier, dest, sva=False):
    """Write the case of a seed with the generator lane's modules (gen,
    casefile) and return its directory."""
    if tier == "M1":
        from . import gen_mx
        gen_mx.write_case(gen_mx.generate(seed), dest)
        return dest
    if tier == "M2":
        from . import gen_m2
        gen_m2.write_case(gen_m2.generate(seed), dest)
        return dest
    try:
        from . import casefile, gen
    except ImportError:
        raise SystemExit("seed mode needs the generator modules (gen, "
                         "casefile); use --cases")
    casefile.write_case(gen.generate(seed, tier, sva=sva), dest)
    return dest


def parse_seeds(s):
    a, _, b = s.partition("..")
    return range(int(a), int(b or a) + 1)


def find_tool(spec, name):
    """--icarus/--verilator value: a path, 'none', or 'auto' (PATH, then
    $OSS_CAD_SUITE/bin)."""
    if spec == "none" or not spec:
        return None
    if spec != "auto":
        return spec
    p = shutil.which(name)
    oss = os.environ.get("OSS_CAD_SUITE")
    if p is None and oss and os.path.exists(os.path.join(oss, "bin", name)):
        p = os.path.join(oss, "bin", name)
    return p


def make_tools(args, cache_root):
    b = run.Build(args.build, args.label)
    tools = run.Tools(b, cache_root=cache_root, timeout=args.timeout,
                      nvc_run_args=tuple(args.nvc_run_arg or ()))
    tools.ghdl = find_tool(args.ghdl, "ghdl")
    tools.iverilog = find_tool(args.icarus, "iverilog")
    tools.verilator = find_tool(args.verilator, "verilator")
    tools.verilator_every = args.verilator_every
    run.probe_build(b, run.worker_env(tools))
    if getattr(args, "baseline", None):
        bb = run.Build(args.baseline, "base")
        base = run.Tools(bb, cache_root=os.path.join(cache_root, "base"),
                         timeout=args.timeout,
                         nvc_run_args=tuple(args.nvc_run_arg or ()))
        base.iverilog = tools.iverilog
        run.probe_build(bb, run.worker_env(base))
        tools.baseline = base
        tools.baseline_configs = tuple(
            x for x in (args.baseline_configs or "").split(",") if x)
    return tools


def add_common(ap):
    ap.add_argument("--build", required=True, help="nvc build directory")
    ap.add_argument("--label", default="nvc")
    ap.add_argument("--ghdl", default="auto", help="ghdl binary, auto or none")
    ap.add_argument("--configs", default=None,
                    help="comma list; default: %s (VHDL), %s (SV)" % (
                        ",".join(run.DEFAULT_CONFIGS),
                        ",".join(run.DEFAULT_CONFIGS_SV)))
    ap.add_argument("--icarus", default="auto",
                    help="iverilog binary, auto or none (SV cases)")
    ap.add_argument("--verilator", default="auto",
                    help="verilator binary, auto or none (clean SV cases)")
    ap.add_argument("--verilator-every", type=int, default=3,
                    help="run Verilator on 1 in N clean SV cases")
    ap.add_argument("--timeout", type=int, default=run.TOOL_TIMEOUT)
    ap.add_argument("--nvc-run-arg", action="append", metavar="ARG",
                    help="extra argument of every nvc run step (triage, "
                    "e.g. --ieee-warnings=off); repeatable")
    ap.add_argument("--report-stable", action="store_true",
                    help="build orders reports itself: no N1 sort")
    ap.add_argument("--baseline", default=None, metavar="BUILD",
                    help="reference build: the same configurations run on "
                    "it too and every difference is reported "
                    "(<cfg>-vs-base.<cfg>)")
    ap.add_argument("--baseline-configs", default=None, metavar="A,B",
                    help="configurations run on the baseline build "
                    "(default: the reference config; M1: mx_ref,"
                    "mx_default,mx_fast)")


def cmd_run(args):
    work = os.path.abspath(args.work)
    tools = make_tools(args, os.path.join(work, "cache"))
    names = run.expand_configs(args.configs.split(",")) if args.configs else None
    status = 0
    for d in find_cases(args.cases):
        case = caseio.load_case(d)
        if case.lang == "mixed":
            from . import mxrun
            results = mxrun.run_case(tools, case, names,
                                     os.path.join(work, "case-" + case.name))
        else:
            results = run.run_case(tools, case, names,
                                   os.path.join(work, "case-" + case.name))
        ld = os.path.join(work, "logs", case.name)
        os.makedirs(ld, exist_ok=True)
        for k, r in results.items():
            with open(os.path.join(ld, k + ".log"), "w") as f:
                f.write("outcome=%s stage=%s rc=%d\n%s" % (
                    r.outcome, r.stage, r.rc, r.text))
        if case.lang == "mixed":
            v = mxrun.compare_case(results, case.meta)
        else:
            v = compare.compare_case(results,
                                     report_stable=args.report_stable,
                                     meta=dict(case.meta, lang=case.lang))
        print("%s: %s" % (case.name, " ".join(
            "%s=%s" % (k, r.outcome) for k, r in results.items())))
        for n in v.notes:
            print("  note: " + n)
        for df in v.diffs:
            print("  %s\n      %s [%s]" % (df.signature(), df.detail,
                                           ",".join(df.rules)))
            status = 1
        if v.blame:
            print("  blame: " + v.blame)
    return status


def cmd_campaign(args):
    out = os.path.abspath(args.out)
    if args.cases:
        ncases = len(find_cases(args.cases))
    else:
        ncases = len(parse_seeds(args.seeds))
    if ncases > campaign.SMOKE_LIMIT and \
       os.environ.get("HDLFUZZ_ALLOW_CAMPAIGN") != "1":
        raise SystemExit("%d cases: campaigns need the owner's go "
                         "(HDLFUZZ_ALLOW_CAMPAIGN=1); limit is %d" %
                         (ncases, campaign.SMOKE_LIMIT))

    def wargs(i, n):
        a = ["--build", args.build, "--label", args.label, "--ghdl",
             args.ghdl, "--out", out, "--icarus", args.icarus,
             "--verilator", args.verilator, "--verilator-every",
             str(args.verilator_every),
             "--timeout", str(args.timeout), "--shard", "%d/%d" % (i, n),
             "--tier", args.tier]
        if args.configs:
            a += ["--configs", args.configs]
        if args.report_stable:
            a.append("--report-stable")
        if args.baseline:
            a += ["--baseline", args.baseline]
        if args.baseline_configs:
            a += ["--baseline-configs", args.baseline_configs]
        if args.sva:
            a.append("--sva")
        for x in args.nvc_run_arg or ():
            a.append("--nvc-run-arg=" + x)
        a += (["--cases"] + args.cases) if args.cases else \
            ["--seeds", args.seeds]
        return a

    cmds = campaign.worker_commands(wargs, args.workers, args.cap)
    if args.dry_run:
        for c, _ in cmds:
            print(" ".join(c))
        return 0
    os.makedirs(out, exist_ok=True)
    tools = make_tools(args, os.path.join(out, "work", "probe"))
    with open(os.path.join(out, "versions.json"), "w") as f:
        json.dump(campaign.versions(tools, out), f, indent=1, sort_keys=True)
    codes = campaign.launch(cmds, out)
    b = campaign.write_buckets(out)
    print("workers exit %s; %d buckets" % (codes, len(b)))
    return 1 if any(codes) else 0


def cmd_worker(args):
    out = os.path.abspath(args.out)
    i, n = map(int, args.shard.split("/"))
    wdir = os.path.join(out, "work", "w%d" % i)
    tools = make_tools(args, wdir)
    names = run.expand_configs(args.configs.split(",")) if args.configs else None
    if args.cases:
        paths = find_cases(args.cases)[i::n]
        items = ((os.path.basename(p), caseio.load_case(p)) for p in paths)
    else:
        seeds = list(parse_seeds(args.seeds))[i::n]

        def gen():
            for s in seeds:
                d = generate_case(s, args.tier,
                                  os.path.join(wdir, "gen", "s%d" % s),
                                  sva=args.sva)
                try:
                    yield s, caseio.load_case(d)
                finally:
                    # a failing case was copied to fail/ before the next
                    # one is asked for; the large tiers (S1W: a case.json of
                    # several MB) would fill the campaign folder otherwise
                    shutil.rmtree(d, ignore_errors=True)
        items = gen()
    done = campaign.worker_loop(tools, items, names, out, wdir, args.tier,
                                report_stable=args.report_stable)
    print("worker %d: %d cases" % (i, done))
    return 0


def cmd_buckets(args):
    b = campaign.write_buckets(os.path.abspath(args.out))
    for s, e in b.items():
        print("%5d  %s  %s  [%s]" % (
            e["count"], s, ",".join(e["cases"]),
            " ".join("%s:%d" % kv for kv in e["configs"].items())))
    return 0


def cmd_svsimuse(args):
    use = campaign.svsim_use(os.path.join(os.path.abspath(args.out),
                                          "cases.jsonl"))
    print("%-12s %7s %7s %9s %9s %8s" % ("config", "runs", "svsim",
                                         "not-used", "fallback", "bodies"))
    for c, u in sorted(use.items()):
        print("%-12s %7d %7d %9d %9d %8d" % (
            c, u["runs"], u["svsim"], u["not_used"], u["fallback"],
            u["bodies"]))
    return 0


def cmd_probe(args):
    from . import probe
    work = os.path.abspath(args.work)
    tools = make_tools(args, os.path.join(work, "cache"))
    times = None
    if args.times and ".." in args.times:
        lo, hi = args.times.split("..")
        times = list(range(int(lo), int(hi) + 1))
    elif args.times:
        times = [int(x) for x in args.times.split(",")]
    if args.isolate:
        path, _, sig = args.isolate.rpartition(".")
        for line in probe.isolate(tools, args.case, args.a, args.b, work,
                                  path, sig, times[-1] if times else 0):
            print(line)
        return 0
    for line in probe.probe(tools, args.case, args.a, args.b, work, times):
        print(line)
    return 0


def cmd_reduce(args):
    from . import reduce_sv
    work = os.path.abspath(args.work)
    tools = make_tools(args, os.path.join(work, "cache"))
    reduce_sv.reduce_case(tools, args.case, args.a, args.b,
                          os.path.abspath(args.out), work, args.budget)
    return 0


def register(sub):
    """Add the runner subcommands to an argparse subparsers object (used by
    hdlfuzz.__main__: `runcli.register(sub)`)."""
    p = sub.add_parser("run", help="run cases in all configurations and compare")
    add_common(p)
    p.add_argument("cases", nargs="+")
    p.add_argument("--work", required=True)
    p.set_defaults(fn=cmd_run)

    for name, fn in (("campaign", cmd_campaign), ("worker", cmd_worker)):
        p = sub.add_parser(name, help="campaign driver" if name == "campaign"
                           else argparse.SUPPRESS)
        add_common(p)
        p.add_argument("--out", required=True)
        p.add_argument("--tier", default="V1")
        p.add_argument("--sva", "--assertions", dest="sva",
                       action="store_true",
                       help="add clocked report processes and SVA assertions")
        g = p.add_mutually_exclusive_group(required=True)
        g.add_argument("--cases", nargs="+")
        g.add_argument("--seeds")
        if name == "campaign":
            p.add_argument("--workers", type=int, default=2)
            p.add_argument("--cap", default=campaign.SLOT_CAP)
            p.add_argument("--dry-run", action="store_true")
        else:
            p.add_argument("--shard", required=True)
        p.set_defaults(fn=fn)

    p = sub.add_parser("probe", help="SV triage: first signals where two "
                       "configurations differ")
    add_common(p)
    p.add_argument("case")
    p.add_argument("--work", required=True)
    p.add_argument("--a", default="ref")
    p.add_argument("--b", default="icarus")
    p.add_argument("--times", help="comma list or range A..B of ns (default: every ns)")
    p.add_argument("--isolate", metavar="PATH.SIGNAL",
                   help="after a probe run: evaluate the combinational "
                   "driver of the signal alone with the probed values at "
                   "the first --times entry and show differing "
                   "subexpressions")
    p.set_defaults(fn=cmd_probe)

    p = sub.add_parser("reduce", help="SV: shrink a case while configs a "
                       "and b still differ the same way")
    add_common(p)
    p.add_argument("case")
    p.add_argument("--work", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--a", default="ref")
    p.add_argument("--b", default="default")
    p.add_argument("--budget", type=int, default=600, help="seconds")
    p.set_defaults(fn=cmd_reduce)

    p = sub.add_parser("buckets", help="summarise cases.jsonl of a campaign")
    p.add_argument("out")
    p.set_defaults(fn=cmd_buckets)

    p = sub.add_parser("svsimuse", help="how many svsim runs of a campaign "
                       "really ran svsim")
    p.add_argument("out")
    p.set_defaults(fn=cmd_svsimuse)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="hdlfuzz.runcli")
    sub = ap.add_subparsers(dest="cmd", required=True)
    register(sub)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
