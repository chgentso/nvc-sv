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


"""Reduced visibility: access specs, probe-log comparison, configurations."""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import access, caseio, compare, run
from hdlfuzz.run import RunResult

REF = """\
P 0 signals 3 actions 5
P 9 get fz_tb.dut.a 0101
P 9 get fz_tb.dut.u0.b 1x1x
P 10 cbreg fz_tb.dut.u0.b ok
P 12 cb fz_tb.dut.u0.b 1111
P 15 scan fz_tb.dut.a 0101
P 15 scan fz_tb.dut.u0.b 1111
P 15 scan fz_tb.dut.c 0
P 20 put fz_tb.dut.c ok
P 20 get fz_tb.dut.c 1
P 99 end
P 99 final fz_tb.dut.a 0101
P 99 final fz_tb.dut.u0.b 1111
P 99 final fz_tb.dut.c 1
P digest 16 0123456789abcdef
"""


def hide(text, name):
    """The log as a run that keeps `name` hidden would write it."""
    out = []
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 4 and f[3] == name:
            if f[2] in ("cb", "cbdel"):
                continue
            if f[2] in ("cbreg", "put", "force", "release"):
                line = " ".join(f[:4] + ["hidden"])
            else:
                line = " ".join(f[:4] + ["<hidden>"])
        out.append(line)
    return "\n".join(out) + "\n"


def cmp(cfg_text, access_="auto", **kw):
    return access.compare_probe_access(cfg_text, REF, "paauto", "paref",
                                       access_, **kw)


class TestSpecs(unittest.TestCase):
    def test_parse(self):
        specs = access.parse_specs(
            ["# comment", "", "r:tb.dut.*  # why", "rw:tb.dut.u0.b",
             "tb.x", "-tb.dut.u0.*"])
        self.assertEqual(specs, [("r", "tb.dut.*"), ("rw", "tb.dut.u0.b"),
                                 ("rw", "tb.x"), ("-", "tb.dut.u0.*")])

    def test_glob(self):
        m = access.glob_match
        self.assertTrue(m("fz_tb.dut.*", "fz_tb.dut.a"))
        self.assertFalse(m("fz_tb.dut.*", "fz_tb.dut.u0.b"))
        self.assertTrue(m("fz_tb.dut.**", "fz_tb.dut.u0.b"))
        self.assertTrue(m("FZ_TB:DUT:**", "fz_tb.dut.u0.u1.c"))
        self.assertTrue(m("fz_tb.dut.u*.b", "fz_tb.dut.u0.b"))
        self.assertTrue(m("fz_tb.**.b", "fz_tb.dut.u0.b"))
        self.assertTrue(m("fz_tb.**", "fz_tb"))
        self.assertFalse(m("fz_tb.dut.u0", "fz_tb.dut.u0.b"))
        # a memory word belongs to its memory
        self.assertTrue(m("fz_tb.dut.mem0", "fz_tb.dut.mem0[3]"))

    def test_requested_last_wins(self):
        specs = access.parse_specs(["r:t.d.**", "-t.d.u0.*", "rw:t.d.u0.b"])
        self.assertEqual(access.requested(specs, "t.d.a"), "r")
        self.assertIsNone(access.requested(specs, "t.d.u0.c"))
        self.assertEqual(access.requested(specs, "t.d.u0.b"), "rw")
        self.assertIsNone(access.requested(specs, "x.y"))


class TestParse(unittest.TestCase):
    def test_lines(self):
        ls = access.parse_probe(REF)
        self.assertEqual(ls[0][0], "signals")
        self.assertIsNone(ls[0][1])
        self.assertEqual(ls[1][:3], ("get", "fz_tb.dut.a", "0101"))
        self.assertEqual(len(ls), 14)
        self.assertFalse([x for x in ls if "digest" in x[3]])
        # a digest that differs is not a difference: the lines are compared
        t = REF.replace("0123456789abcdef", "fedcba9876543210")
        self.assertEqual(access.parse_probe(t), ls)
        self.assertEqual(access.hidden_names(ls), set())

    def test_hidden(self):
        ls = access.parse_probe(hide(REF, "fz_tb.dut.u0.b"))
        self.assertEqual(access.hidden_names(ls), {"fz_tb.dut.u0.b"})


class TestCompare(unittest.TestCase):
    def test_equal(self):
        self.assertIsNone(cmp(REF))

    def test_hidden_signal_accepted(self):
        self.assertIsNone(cmp(hide(REF, "fz_tb.dut.u0.b")))
        self.assertIsNone(cmp(hide(hide(REF, "fz_tb.dut.u0.b"),
                                   "fz_tb.dut.c")))

    def test_stale_value(self):
        d = cmp(REF.replace("P 9 get fz_tb.dut.a 0101",
                            "P 9 get fz_tb.dut.a 0100"))
        self.assertEqual(d.kind, "stale-value")
        self.assertTrue(d.signature().startswith(
            "l1-probe/paauto-vs-paref/stale-value/"))

    def test_stale_value_in_final(self):
        d = cmp(REF.replace("P 99 final fz_tb.dut.c 1",
                            "P 99 final fz_tb.dut.c 0"))
        self.assertEqual(d.kind, "stale-value")

    def test_missing_and_extra(self):
        short = REF.replace("P 15 scan fz_tb.dut.c 0\n", "")
        self.assertEqual(cmp(short).kind, "missing-line")
        longer = REF.replace("P 99 end\n", "P 99 end\nP 99 get fz_tb.dut.a 0\n")
        self.assertEqual(cmp(longer).kind, "extra-line")

    def test_hidden_flips(self):
        # hidden at the get, readable at the final dump
        t = REF.replace("P 9 get fz_tb.dut.u0.b 1x1x",
                        "P 9 get fz_tb.dut.u0.b <hidden>")
        self.assertEqual(cmp(t).kind, "hidden-flips")

    def test_hidden_under_full(self):
        t = hide(REF, "fz_tb.dut.c")
        self.assertIsNone(cmp(t, "auto"))
        self.assertEqual(cmp(t, "full").kind, "hidden-under-full")

    def test_hidden_observer(self):
        t = hide(REF, "fz_tb.dut.c")
        self.assertEqual(cmp(t, observed=["fz_tb.dut.c"]).kind,
                         "hidden-observer")
        self.assertIsNone(cmp(t, observed=["fz_tb.dut.a"]))

    def test_hidden_requested(self):
        t = hide(REF, "fz_tb.dut.u0.b")
        specs = access.parse_specs(["r:fz_tb.dut.u0.*"])
        self.assertEqual(cmp(t, "file", specs=specs).kind, "hidden-requested")
        specs = access.parse_specs(["r:fz_tb.dut.u0.*", "-fz_tb.dut.u0.b"])
        self.assertIsNone(cmp(t, "file", specs=specs))

    def test_probe_error_line(self):
        t = REF.replace("P 99 end", "P 99 ERROR fz_tb.dut.a is hidden but "
                        "vpiNvcAccess is 1\nP 99 end")
        self.assertEqual(cmp(t).kind, "probe-error")

    def test_sv_callbacks_per_time_step(self):
        """SV: glitches may vanish, so the callbacks of one signal in one
        time step count as one with the last value, and a callback the
        reference has and the configuration has not is accepted; a
        different value or a callback only the configuration has is not."""
        ref = REF.replace("P 12 cb fz_tb.dut.u0.b 1111\n",
                          "P 12 cb fz_tb.dut.u0.b 0000\n"
                          "P 12 cb fz_tb.dut.u0.b 1111\n"
                          "P 12 cb fz_tb.dut.a 0111\n"
                          "P 12 cb fz_tb.dut.a 0101\n")
        # no glitch, and no callback for a: accepted
        self.assertIsNone(access.compare_probe_access(
            REF, ref, "paauto", "paref", "auto", sv=True))
        # VHDL (default): every callback counts
        self.assertIsNotNone(access.compare_probe_access(
            REF, ref, "paauto", "paref", "auto"))
        # a wrong end-of-step value is a difference
        bad = REF.replace("P 12 cb fz_tb.dut.u0.b 1111",
                          "P 12 cb fz_tb.dut.u0.b 1011")
        self.assertEqual(access.compare_probe_access(
            bad, ref, "paauto", "paref", "auto", sv=True).kind,
            "stale-value")
        # a callback the reference run does not have
        extra = REF.replace("P 12 cb fz_tb.dut.u0.b 1111\n",
                            "P 12 cb fz_tb.dut.u0.b 1111\n"
                            "P 14 cb fz_tb.dut.u0.b 1111\n")
        self.assertEqual(access.compare_probe_access(
            extra, ref, "paauto", "paref", "auto", sv=True).kind,
            "extra-callback")
        # the other lines are still compared
        stale = REF.replace("P 15 scan fz_tb.dut.a 0101",
                            "P 15 scan fz_tb.dut.a 0111")
        self.assertEqual(access.compare_probe_access(
            stale, ref, "paauto", "paref", "auto", sv=True).kind,
            "stale-value")

    def test_callback_lines_of_hidden_signal_in_ref(self):
        # the reference has callbacks, the hidden run has none
        self.assertNotIn("cb fz_tb.dut.u0.b", hide(REF, "fz_tb.dut.u0.b"))
        self.assertIsNone(cmp(hide(REF, "fz_tb.dut.u0.b")))


def result(name, text, outcome="ok"):
    return RunResult(name, outcome=outcome, text=text)


class TestCaseCompare(unittest.TestCase):
    META = {"lang": "sv", "observed": ["fz_tb.dut.a"],
            "access": ["r:fz_tb.dut.u0.*"]}

    def test_pair_through_compare_case(self):
        res = {"paref": result("paref", REF),
               "padefault": result("padefault", REF),
               "paauto": result("paauto", hide(REF, "fz_tb.dut.c")),
               "pafull": result("pafull", hide(REF, "fz_tb.dut.c")),
               "pafile": result("pafile", hide(REF, "fz_tb.dut.u0.b"))}
        v = compare.compare_case(res, meta=self.META)
        sigs = v.signatures()
        self.assertEqual(len(sigs), 2, sigs)
        self.assertTrue(any("pafull-vs-paref/hidden-under-full" in s
                            for s in sigs))
        self.assertTrue(any("pafile-vs-paref/hidden-requested" in s
                            for s in sigs))
        self.assertEqual(v.info["paauto.hidden_names"], 1)

    def test_no_plain_reference_needed(self):
        res = {"paref": result("paref", REF),
               "paauto": result("paauto", REF)}
        self.assertEqual(compare.compare_case(res).diffs, [])

    def test_outcome_difference(self):
        res = {"paref": result("paref", REF),
               "paauto": result("paauto", "", "failure")}
        v = compare.compare_case(res)
        self.assertEqual(v.diffs[0].level, "L0")


class TestConfigs(unittest.TestCase):
    def test_groups(self):
        self.assertEqual(run.expand_configs(["ref", "vis"]),
                         ["ref"] + list(run.VIS_CONFIGS))
        self.assertEqual(run.expand_configs(["pvis"]),
                         list(run.PROBE_ACCESS_CONFIGS))
        self.assertEqual(run.expand_configs(["probe"]),
                         list(run.PROBE_CONFIGS))
        for n in run.VIS_CONFIGS + run.PROBE_ACCESS_CONFIGS:
            self.assertIn(n, run.CONFIGS)

    def test_access_settings(self):
        for n in ("acc_auto", "svsim_auto", "paauto"):
            self.assertIn("--access=auto", run.CONFIGS[n].run_args)
        for n in ("acc_full", "svsim_full", "pafull"):
            self.assertIn("--access=full", run.CONFIGS[n].run_args)
        for n in ("svsim_auto", "svsim_full", "svsim_file"):
            self.assertIn("--sv-engine=fast", run.CONFIGS[n].elab_args)
            self.assertIn("sv_engine", run.CONFIGS[n].needs)
            # no waveform, no plug-in: both make svsim fall back
            self.assertFalse(run.CONFIGS[n].waves)
            self.assertFalse(run.CONFIGS[n].probe)
            self.assertTrue(run.CONFIGS[n].svsim)
        pa = run.PROBE_ACCESS_CONFIGS + run.PROBE_ACCESS_SVSIM_CONFIGS
        for n in pa:
            self.assertTrue(run.CONFIGS[n].probe)
            self.assertTrue(run.CONFIGS[n].byname)
            self.assertFalse(run.CONFIGS[n].waves)
        # the compare tables follow the run table
        self.assertEqual(set(pa), set(compare.PROBE_ACCESS_NAMES))
        for n, a in compare.PROBE_ACCESS_ACCESS.items():
            self.assertEqual(run.CONFIGS[n].access, a)

    def test_old_names_unchanged(self):
        self.assertEqual(run.CONFIGS["ref"].run_args, ())
        self.assertEqual(run.DEFAULT_CONFIGS_SV[0], "ref")
        self.assertNotIn("acc_auto", run.DEFAULT_CONFIGS_SV)


STUB = '''#!{py}
import os, sys
a = sys.argv[1:]
if "--help" in a:
    print("usage: nvc  --rtl-islands --sv-engine=SPEC {opts}")
    sys.exit(0)
if "--version" in a:
    print("nvc stub")
    sys.exit(0)
work = [x for x in a if x.startswith("--work=")][0][7:]
os.makedirs(work, exist_ok=True)
if "-a" in a or "-e" in a:
    sys.exit(0)
print("RUN " + " ".join(a))
print("BYNAME=" + os.environ.get("NVC_PROBE_BYNAME", "-"))
print("FZ END")
sys.exit(0)
'''


class TestRunPlumbing(unittest.TestCase):
    def build(self, tmp, opts):
        b = os.path.join(tmp, "nvc")
        os.makedirs(os.path.join(b, "bin"))
        os.makedirs(os.path.join(b, "lib"))
        p = os.path.join(b, "bin", "nvc-sv")
        with open(p, "w") as f:
            f.write(STUB.format(py=sys.executable, opts=opts))
        os.chmod(p, 0o755)
        open(os.path.join(b, "lib", "vpi_test.so"), "w").close()
        return run.Build(b)

    def case(self, tmp, access_file):
        d = os.path.join(tmp, "case")
        os.makedirs(d)
        with open(os.path.join(d, "dut.sv"), "w") as f:
            f.write("// stub\n")
        meta = '{"format": 1, "run": {"lang": "sv", "files": ["dut.sv"], ' \
               '"top": "fz_tb", "stop_time_ns": 100, "end_marker": "FZ END"'
        if access_file:
            with open(os.path.join(d, "access.txt"), "w") as f:
                f.write("r:fz_tb.dut.*\n")
            meta += ', "access_file": "access.txt"'
        with open(os.path.join(d, "case.json"), "w") as f:
            f.write(meta + "}}")
        return caseio.load_case(d)

    def run_cfgs(self, opts, access_file, names):
        with tempfile.TemporaryDirectory() as tmp:
            b = self.build(tmp, opts)
            tools = run.Tools(b, cache_root=os.path.join(tmp, "cache"),
                              timeout=20)
            case = self.case(tmp, access_file)
            return run.run_case(tools, case, names, os.path.join(tmp, "w"))

    def test_skipped_while_the_build_lacks_the_option(self):
        res = self.run_cfgs("", True, ["ref", "acc_auto", "svsim_file"])
        self.assertFalse(res["acc_auto"].available)
        self.assertIn("access", res["acc_auto"].text)
        self.assertFalse(res["svsim_file"].available)
        self.assertEqual(compare.compare_case(res).diffs, [])

    def test_access_options_passed_to_the_run(self):
        res = self.run_cfgs("--access=SPEC --access-file=FILE", True,
                            ["acc_auto", "acc_full", "svsim_file"])
        self.assertIn("--access=auto", res["acc_auto"].text)
        self.assertIn("--access=full", res["acc_full"].text)
        t = res["svsim_file"].text
        self.assertIn("--access-file=", t)
        self.assertIn("access.txt", t)
        self.assertNotIn("{access_file}", t)

    def test_case_without_access_file(self):
        res = self.run_cfgs("--access=SPEC --access-file=FILE", False,
                            ["acc_auto", "acc_file"])
        self.assertTrue(res["acc_auto"].available)
        self.assertFalse(res["acc_file"].available)
        self.assertIn("no access file", res["acc_file"].text)

    def test_capabilities(self):
        for opts, a, f in (("", False, False), ("--access=SPEC", True, False),
                           ("--access=SPEC --access-file=F", True, True),
                           ("--access-file=F", False, True)):
            with tempfile.TemporaryDirectory() as tmp:
                b = self.build(tmp, opts)
                caps = run.probe_build(b)
                self.assertEqual((caps["access"], caps["access_file"]),
                                 (a, f), opts)

    def test_worker_removes_generated_cases(self):
        """Seed mode: the generated case folders do not pile up in the
        campaign folder (an S1W case.json is several MB)."""
        from hdlfuzz import runcli
        with tempfile.TemporaryDirectory() as tmp:
            b = self.build(tmp, "--rtl-islands")
            out = os.path.join(tmp, "out")
            os.makedirs(out)
            rc = runcli.main(["worker", "--build", b.path, "--out", out,
                              "--tier", "S1R", "--seeds", "0..2", "--shard",
                              "0/1", "--ghdl", "none", "--icarus", "none",
                              "--verilator", "none", "--configs", "ref"])
            self.assertEqual(rc, 0)
            with open(os.path.join(out, "cases.jsonl")) as f:
                self.assertEqual(len(f.readlines()), 3)
            gen = os.path.join(out, "work", "w0", "gen")
            self.assertEqual(os.listdir(gen), [])

    def test_byname_probe(self):
        res = self.run_cfgs("--access=SPEC", False, ["paauto", "pref"])
        self.assertIn("BYNAME=1", res["paauto"].text)
        self.assertIn("BYNAME=-", res["pref"].text)
        self.assertIn("--access=auto", res["paauto"].text)


if __name__ == "__main__":
    unittest.main()
