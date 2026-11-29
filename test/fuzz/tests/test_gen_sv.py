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


import copy
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import casefile, caseio, gen, gen_sv, ir, svir
from hdlfuzz.svir import SvT, SRef, SAssign, SComb, SAsg


class TestGenSv(unittest.TestCase):
    def test_deterministic_bytes(self):
        for seed in (0, 1, 777, 2 ** 63 + 5):
            a = casefile.render(gen_sv.generate(seed))
            b = casefile.render(gen.generate(seed, tier="S1"))
            self.assertEqual(a, b)

    def test_seeds_differ(self):
        self.assertNotEqual(casefile.render(gen_sv.generate(1))["dut.sv"],
                            casefile.render(gen_sv.generate(2))["dut.sv"])

    def test_legal_and_round_trip(self):
        for seed in range(120):
            c = gen_sv.generate(seed)
            self.assertEqual(svir.errors(c), [], "seed %d" % seed)
            files = casefile.render(c)
            c2 = ir.from_json(json.loads(files["case.json"])["ir"])
            self.assertEqual(c, c2)
            self.assertEqual(casefile.render(c2), files)

    def test_profiles_and_observers(self):
        for p in sorted(gen_sv.PROFILES):
            for obs in ("full", "sparse"):
                for seed in range(4):
                    c = gen_sv.generate(seed, profile=p, observers=obs)
                    self.assertEqual(c.profile, p)
                    self.assertEqual(svir.errors(c), [],
                                     "%s %s seed %d" % (p, obs, seed))
                    mons = [it for m in c.design.modules
                            for it in svir.walk_items(m.items)
                            if isinstance(it, svir.SMonitor)]
                    if obs == "sparse":
                        self.assertEqual(mons, [])
                        self.assertFalse(c.tb.observe.vcd)
                        self.assertEqual(c.tb.dump, [])

    def test_feature_coverage(self):
        """Over 300 seeds every S1 construct appears somewhere."""
        seen = set()
        for seed in range(300):
            seen |= set(gen_sv.generate(seed).features)
        for f in ("star", "always_comb", "struct", "ram", "ram-init",
                  "genfor", "genif", "hier", "gclk", "cdiv", "negedge",
                  "reset-sync", "reset-async", "div", "shift", "ipsel-oor",
                  "bsel-dyn", "mem-oor", "write-oor", "xz-input", "xconst",
                  "case-casez", "case-unique", "case-priority", "locals",
                  "nba-comb", "in-fall", "in-rise", "in-offset", "wide",
                  "clean", "obs:sparse", "obs:full"):
            self.assertIn(f, seen)

    def test_clean_cases(self):
        n = 0
        for seed in range(150):
            c = gen_sv.generate(seed)
            if not c.clean:
                continue
            n += 1
            self.assertTrue(c.tb.reset is not None)
            for i in c.tb.inputs:
                self.assertFalse(any(ch in "xz" for v in i.values
                                     for ch in v))
            text = casefile.render(c)["dut.sv"]
            self.assertNotRegex(text, r"'s?b[01]*[xz]")
        self.assertGreater(n, 20)

    def test_case_dir(self):
        c = gen_sv.generate(9)
        with tempfile.TemporaryDirectory() as d:
            casefile.write_case(c, d)
            self.assertEqual(sorted(os.listdir(d)),
                             ["case.json", "dut.sv", "tb.sv"])
            self.assertEqual(casefile.load_case(d), c)
            rc = caseio.load_case(d)
            self.assertEqual(rc.lang, "sv")
            self.assertEqual(rc.top, "fz_tb")
            self.assertEqual(rc.meta["seed"], 9)
            self.assertEqual([os.path.basename(f) for f in rc.files],
                             ["dut.sv", "tb.sv"])


class TestCheckSv(unittest.TestCase):
    def find(self, pred, profile=None):
        for seed in range(400):
            c = gen_sv.generate(seed, profile)
            for m in c.design.modules:
                for it in m.items:
                    if pred(m, it):
                        return c, m, it
        self.fail("no matching item")

    def test_two_drivers(self):
        c, m, it = self.find(lambda m, it: isinstance(it, SAssign) and
                             isinstance(it.target, SRef))
        m.items.append(copy.deepcopy(it))
        self.assertTrue(any("two drivers" in e for e in svir.errors(c)))

    def test_star_reads_t0_event(self):
        def pred(m, it):
            return isinstance(it, SComb) and it.star
        c, m, it = self.find(pred)
        noisy = [s for s in m.signals if not s.quiet and
                 isinstance(s.t, SvT)]
        if not noisy:
            self.skipTest("no non-quiet signal")
        s = noisy[0]
        it.body.insert(0, SAsg(SRef(s.t, svir.item_rw(it)[1].pop()),
                               SRef(s.t, s.name)))
        errs = svir.errors(c)
        self.assertTrue(any("event at time 0" in e or "type of" in e
                            for e in errs), errs)

    def test_derived_clock_rule(self):
        def pred(m, it):
            return isinstance(it, svir.SFF) and it.clock == "cdiv" and \
                any("c2p" in s.times and isinstance(s.t, SvT)
                    for s in m.signals)
        c, m, it = self.find(pred, "multiclk")
        sig = {s.name: s for s in m.signals}
        fast = [s for s in m.signals if "c2p" in s.times and
                isinstance(s.t, SvT)]
        if not fast:
            self.skipTest("no clk2-edge signal")
        tgt = svir.item_rw(it)[1].pop()
        it.body.append(SAsg(SRef(svir.as_vec(sig[tgt].t), tgt),
                            SRef(fast[0].t, fast[0].name), True))
        self.assertTrue(any("derived clock" in e for e in svir.errors(c)))

    def test_comb_loop(self):
        c, m, it = self.find(lambda m, it: isinstance(it, SAssign) and
                             isinstance(it.target, SRef) and
                             not svir.expr_reads(it.value) & {"clk"} and
                             any(s.name == it.target.name and
                                 s.kind == "comb" for s in m.signals))
        n = it.target.name
        t = it.target.t
        # read itself: rank not lower
        it.value = svir.SBin(svir.bin_type("^", t, t), "^", SRef(t, n),
                             SRef(t, n))
        self.assertTrue(any("rank" in e for e in svir.errors(c)))

    def test_tb_timing_rules(self):
        c = gen_sv.generate(3, "multiclk")
        bad = copy.deepcopy(c)
        for cl in bad.tb.clocks:
            if cl.port != "clk":
                cl.phase_ns = 10
        if bad.tb.clocks[1:]:
            self.assertTrue(any("may meet" in e for e in svir.errors(bad)))
        bad = copy.deepcopy(c)
        if bad.tb.inputs:
            bad.tb.inputs[0].values[0] = "x" * len(bad.tb.inputs[0].values[0])
            self.assertTrue(any("first value" in e
                                for e in svir.errors(bad)))


class TestReduceHelpers(unittest.TestCase):
    def test_paths_and_prune(self):
        from hdlfuzz import reduce_sv
        c = gen_sv.generate(17, "hier")
        paths = list(reduce_sv._expr_paths(c))
        self.assertTrue(paths)
        p = paths[0]
        e = reduce_sv._get(c, p)
        reduce_sv._set(c, p, svir.SConst(e.t, "0" * e.t.w))
        self.assertIsInstance(reduce_sv._get(c, p), svir.SConst)
        self.assertTrue(list(reduce_sv._stmt_list_paths(c)))
        top = next(m for m in c.design.modules if m.name == "m0")
        top.items = [it for it in top.items
                     if not isinstance(it, svir.SInst)]
        reduce_sv._prune_modules(c)
        self.assertEqual([m.name for m in c.design.modules], ["m0"])

    def test_target_keys(self):
        from hdlfuzz import compare, reduce_sv
        v = compare.Verdict()
        v.diffs.append(compare.Difference("L1", "report", "default", "ref",
                                          "glitch-within-time", "x"))
        self.assertEqual(reduce_sv.target_keys(v), set())
        v.diffs.append(compare.Difference("L1", "vcd", "nofast", "ref",
                                          "value", "vec/later"))
        self.assertEqual(reduce_sv.target_keys(v),
                         {("l1-vcd", "islands-vs-ref", "value")})


if __name__ == "__main__":
    unittest.main()
