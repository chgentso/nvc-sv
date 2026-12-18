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

"""Tier M1 (gen_mx, mxrun): generator rules, emitters, trace comparison
and the baseline mode.  No simulator needed."""

import json
import os
import tempfile
import unittest

from hdlfuzz import caseio, compare, gen_mx, mxrun, run


def result(name, text, outcome="ok"):
    r = run.RunResult(name)
    r.text, r.outcome = text, outcome
    return r


META = {"probes": [["m0", [["b0", 0, "bus", "sv"], ["b0", 1, "bus", "sv"]]],
                   ["m1", [["p0", 0, "inout", "vhdl"]]]],
        "end_ps": 10000}


class TestGenerator(unittest.TestCase):

    def test_deterministic(self):
        for seed in (0, 7, 123):
            a = gen_mx.render(gen_mx.generate(seed))
            b = gen_mx.render(gen_mx.generate(seed))
            self.assertEqual(a, b)

    def test_rules_hold(self):
        # check() recomputes the nodes from the IR: polarity, loops, port
        # mode direction, clean enables, phases, stimulus times
        for seed in range(300):
            case = gen_mx.generate(seed)
            self.assertEqual(gen_mx.check(case), [], "seed %d" % seed)

    def test_jumper_has_no_clocked_driver(self):
        # a jumper module (.pa(w), .pb(w)) has no clk: seed 130 once gave
        # it an always @(negedge clk) driver that could not be elaborated
        for seed in list(range(300)) + [130]:
            case = gen_mx.generate(seed)
            for m in case["modules"]:
                if m["kind"] == "short":
                    self.assertFalse(
                        [it for it in m["items"] if it["k"] == "ptri"],
                        "seed %d" % seed)

    def test_languages_alternate(self):
        for seed in range(100):
            case = gen_mx.generate(seed)
            mods = {m["name"]: m for m in case["modules"]}
            for m in case["modules"]:
                for inst in m["insts"]:
                    self.assertNotEqual(m["lang"], mods[inst["mod"]]["lang"])
                if m["lang"] == "vhdl":
                    for it in m["items"]:
                        self.assertNotIn(it["k"], ("mixs", "bufif"))
                        if it["k"] == "weak":
                            self.assertEqual(it["form"], "vhdl")

    def test_coverage(self):
        seen = set()
        for seed in range(200):
            seen |= set(gen_mx.generate(seed)["features"])
        for f in ("top:vhdl", "top:sv", "depth:3", "port:vhdl:inout",
                  "port:sv:inout", "port:vhdl:out", "port:sv:out",
                  "port:vhdl:in", "port:sv:in", "item:ptri", "item:weak",
                  "item:bufif", "item:mixs", "net:tri1", "short", "slice",
                  "varinit", "weak:prim", "weak:vhdl"):
            self.assertIn(f, seen)

    def test_check_finds_violations(self):
        case = gen_mx.generate(5)
        top = next(m for m in case["modules"] if m["top"])
        bus = next(s for s in top["sigs"] if s["kind"] == "bus")
        # weak drivers of both polarities on one net
        top["items"] += [
            {"k": "weak", "t": {"sig": bus["name"], "lo": 0, "hi": 0},
             "v": "1", "en": None, "form": "vhdl"},
            {"k": "weak", "t": {"sig": bus["name"], "lo": 0, "hi": 0},
             "v": "0", "en": None, "form": "vhdl"}]
        # a zero-delay loop and an enable that is not clean
        ref = {"o": "ref", "sig": bus["name"], "lo": 0, "hi": 0}
        top["items"].append({"k": "tri", "t": {"sig": bus["name"], "lo": 0,
                                               "hi": 0},
                             "en": ref, "d": {"o": "not", "a": ref}})
        top["stim"].append([5000, "clk", "1"])
        errs = " | ".join(gen_mx.check(case))
        self.assertIn("both polarities", errs)
        self.assertIn("zero-delay loop", errs)
        self.assertIn("not clean", errs)
        self.assertIn("on a clock edge", errs)

    def test_vector_feedback(self):
        flagged = [s for s in range(300)
                   if "vecfb" in gen_mx.generate(s)["features"]]
        self.assertTrue(flagged)
        for seed in flagged[:5]:
            self.assertTrue(gen_mx.vector_feedback(gen_mx.generate(seed)))

    def test_stimulus_polarity_checked(self):
        # a weak stimulus letter against the polarity of the net's pulls
        for seed in range(200):
            case = gen_mx.generate(seed)
            top = next(m for m in case["modules"] if m["top"])
            ev = [e for e in top["stim"] if "H" in e[2] or "L" in e[2]]
            if ev:
                break
        t, name, v = ev[0]
        flip = v.translate(str.maketrans("HL", "LH"))
        top["stim"].append([t + 1000, name, flip])
        self.assertTrue(any("both polarities" in e
                            for e in gen_mx.check(case)))

    def test_oracle_scalar_ports(self):
        # vector ports of the oracle are one scalar port per bit
        for seed in range(30):
            case = gen_mx.generate(seed)
            files = gen_mx.render(case)
            for m in case["modules"]:
                if m["kind"] == "short":
                    continue
                o = files["or_%s.sv" % m["name"]]
                for p in m["ports"]:
                    if p["w"] > 1:
                        self.assertNotIn(" %s," % p["name"], o)
                        for i in range(p["w"]):
                            self.assertIn("%s__%d" % (p["name"], i), o)

    def test_write_and_load(self):
        with tempfile.TemporaryDirectory() as d:
            gen_mx.write_case(gen_mx.generate(3), d)
            case = caseio.load_case(d)
            self.assertEqual(case.lang, "mixed")
            self.assertEqual(case.top, "m0")
            self.assertEqual(case.end_marker, "FZ END")
            for n in case.meta["files"] + case.meta["oracle_files"]:
                self.assertTrue(os.path.exists(os.path.join(d, n)))
            self.assertTrue(all(n.endswith(".sv")
                                for n in case.meta["oracle_files"]))
            with open(os.path.join(d, "case.json")) as f:
                ir = json.load(f)["ir"]
            self.assertEqual(gen_mx.render(ir), gen_mx.render(
                gen_mx.generate(3)))

    def test_emit_forms(self):
        # the mixed design prints each module in its language, the oracle
        # every module in SystemVerilog; VHDL 'H'/'L' becomes a weak assign
        for seed in range(40):
            case = gen_mx.generate(seed)
            files = gen_mx.render(case)
            for m in case["modules"]:
                o = files["or_%s.sv" % m["name"]]
                self.assertIn("module %s" % m["name"], o)
                self.assertNotIn("std_logic", o)
                if m["lang"] == "vhdl":
                    t = files[m["name"] + ".vhd"]
                    self.assertIn("entity %s is" % m["name"], t)
                    if any(it["k"] == "weak" for it in m["items"]):
                        self.assertIn("assign (weak1, weak0)", o)
                    # no character comparison of a constant
                    self.assertNotIn("'1' = '1'", t)
                for it in m["items"]:
                    if it["k"] in ("ff", "ptri"):
                        self.assertIn("if ($time != 0)", o)


class TestTrace(unittest.TestCase):

    def test_letter(self):
        cases = {"St0": "0", "St1": "1", "StX": "X", "Su1": "1",
                 "Pu0": "L", "We1": "H", "La0": "L", "HiZ": "Z",
                 "WeX": "W", "PuX": "W", "Hi0": "0", "Hi1": "1",
                 "U": "U", "x": "X", "h": "H", "-": "-", "65X": "?"}
        for tok, want in cases.items():
            self.assertEqual(mxrun.letter(tok), want, tok)

    def test_parse(self):
        tr, hi = mxrun.parse_trace(
            "FZS 500 m0 St0 We1\n** Note: x\nFZS 500 m1 U\nFZS 1500 m0 "
            "Hi0 HiZ\n")
        self.assertEqual(tr, {"m0": {500: "0H", 1500: "0Z"},
                              "m1": {500: "U"}})
        self.assertEqual(hi, 1)

    def test_compare(self):
        ref = result("or_ref", "FZS 500 m0 St0 StX\nFZS 500 m1 StX\n")
        got = result("mx_ref", "FZS 500 m0 0 X\nFZS 500 m1 U\n")
        ds = mxrun.compare_traces(got, ref, META, "mx_ref", "or_ref")
        self.assertEqual([d.signature() for d in ds],
                         ["l1-trace/mx_ref-vs-or_ref/vhdl.inout/x-u"])
        self.assertIn("500 ps m1.p0(0)", ds[0].detail)
        # one sample fewer
        got2 = result("mx_ref", "FZS 500 m0 St0 StX\n")
        ds = mxrun.compare_traces(got2, ref, META, "mx_ref", "or_ref")
        self.assertEqual([d.kind for d in ds], ["missing-samples"])

    def test_disputed(self):
        ref = result("or_ref", "FZS 500 m0 St1 St0\nFZS 500 m1 St1\n")
        ica = result("or_icarus", "FZS 500 m0 We1 St0\nFZS 500 m1 We1\n")
        got = result("mx_ref", "FZS 500 m0 We1 St0\nFZS 500 m1 H\n")
        ds = mxrun.compare_traces(got, ref, META, "mx_ref", "or_ref",
                                  alt=ica)
        self.assertEqual(sorted(d.signature() for d in ds), [
            "l1-trace/mx_ref-vs-or_ref/sv.bus/1-h/disputed",
            "l1-trace/mx_ref-vs-or_ref/vhdl.inout/1-h/disputed"])

    def test_icarus_alone_does_not_dispute(self):
        # Icarus differs from both: the mixed difference still counts
        ref = result("or_ref", "FZS 500 m0 St1 St0\nFZS 500 m1 We1\n")
        ica = result("or_icarus", "FZS 500 m0 St1 St0\nFZS 500 m1 St1\n")
        got = result("mx_ref", "FZS 500 m0 St1 St0\nFZS 500 m1 1\n")
        ds = mxrun.compare_traces(got, ref, META, "mx_ref", "or_ref",
                                  alt=ica)
        self.assertEqual([d.signature() for d in ds],
                         ["l1-trace/mx_ref-vs-or_ref/vhdl.inout/h-1/disputed"])
        got = result("mx_ref", "FZS 500 m0 St1 St0\nFZS 500 m1 X\n")
        ds = mxrun.compare_traces(got, ref, META, "mx_ref", "or_ref",
                                  alt=ica)
        self.assertEqual([d.signature() for d in ds],
                         ["l1-trace/mx_ref-vs-or_ref/vhdl.inout/h-x"])

    def test_vecfb_hint(self):
        meta = dict(META, features=["vecfb"])
        res = {"or_ref": result("or_ref", "FZS 500 m0 St0 St1\n"),
               "mx_ref": result("mx_ref", "x", "deltalimit")}
        sigs = mxrun.compare_case(res, meta).signatures()
        self.assertIn("l0-outcome/mx_ref-vs-or_ref/deltalimit-ok/vecfb", sigs)
        sigs = mxrun.compare_case(res, META).signatures()
        self.assertIn("l0-outcome/mx_ref-vs-or_ref/deltalimit-ok", sigs)

    def test_verdict_and_baseline(self):
        res = {"or_ref": result("or_ref", "FZS 500 m0 St0 St1\nFZS 500 m1 "
                                "StX\n"),
               "mx_ref": result("mx_ref", "FZS 500 m0 St0 St1\nFZS 500 m1 "
                                "X\n"),
               "base.mx_ref": result("base.mx_ref", "FZS 500 m0 St0 St1\n"
                                     "FZS 500 m1 U\n"),
               "mx_fast": result("mx_fast", "boom", "crash"),
               "base.mx_fast": result("base.mx_fast", "FZS 500 m0 St0 St1\n"
                                      "FZS 500 m1 X\n")}
        res["base.mx_ref"].config = "base.mx_ref"
        res["base.mx_fast"].config = "base.mx_fast"
        v = mxrun.compare_case(res, META)
        sigs = v.signatures()
        self.assertIn("l1-trace/mx_ref-vs-base.mx_ref/vhdl.inout/u-x", sigs)
        self.assertIn("l0-crash/mx_fast/unknown", sigs)
        self.assertIn("l0-outcome/mx_fast-vs-or_ref/crash-ok", sigs)
        self.assertIn("l0-outcome/mx_fast-vs-base.mx_fast/crash-ok", sigs)
        self.assertFalse(any(s.startswith("l1-trace/mx_ref-vs-or_ref")
                             for s in sigs))


class TestBaselineOtherTiers(unittest.TestCase):

    def test_base_pairs_with_same_config(self):
        text = "** Note: 10ns+1: FZ S 1 0101\n** Note: 20ns+0: FZ END\n"
        text2 = "** Note: 10ns+1: FZ S 1 0111\n** Note: 20ns+0: FZ END\n"
        res = {"ref": result("ref", text), "default": result("default", text),
               "base.ref": result("base.ref", text2)}
        res["base.ref"].config = "base.ref"
        v = compare.compare_case(res, meta={"lang": "vhdl"})
        sigs = v.signatures()
        self.assertTrue(sigs)
        self.assertTrue(all("-vs-base.ref" in s or "base.ref" in s
                            for s in sigs), sigs)
        # the islands are still compared with ref only
        self.assertFalse(any(s.startswith("l1-report/default") or
                             "islands-vs" in s for s in v.signatures(True)))

    def test_rebase_text(self):
        def tools(path):
            b = run.Build.__new__(run.Build)
            b.path = path
            return run.Tools(b)
        cur, base = tools("/x/new"), tools("/x/old")
        self.assertEqual(run.rebase_text(
            "** Note: loading plugin /x/old/lib/vhpi_test.so\n", base, cur),
            "** Note: loading plugin /x/new/lib/vhpi_test.so\n")
        self.assertEqual(run.rebase_text("x /x/older/y", base, cur),
                         "x /x/older/y")

    def test_baseline_names(self):
        t = run.Tools(run.Build.__new__(run.Build))
        self.assertEqual(run.baseline_names(t, ["ref", "default"]), ["ref"])
        t.baseline_configs = ("default", "svsim")
        self.assertEqual(run.baseline_names(t, ["ref", "default"]),
                         ["default"])


if __name__ == "__main__":
    unittest.main()
