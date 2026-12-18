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
                  "genfor", "genif", "hier", "gclk", "cdiv", "clk-bsel",
                  "negedge",
                  "reset-sync", "reset-async", "div", "shift", "ipsel-oor",
                  "bsel-dyn", "mem-oor", "write-oor", "xz-input", "xconst",
                  "case-casez", "case-unique", "case-priority", "locals",
                  "nba-comb", "in-fall", "in-rise", "in-offset", "wide",
                  "clean", "obs:sparse", "obs:full",
                  "arst-else-only", "ram-arst-else", "ram-arst-rst",
                  "const-init", "partial-reset-slice", "arst-xz-edge"):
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


def unread_nets(m, mods):
    """Non-port nets of module m that nothing reads: no item, no instance
    input, no output port."""
    read = set()
    for it in svir.walk_items(m.items):
        if isinstance(it, svir.SInst):
            ins = {p.name for p in mods[it.module].ports if p.dir == "in"}
            read |= {pm.actual for pm in it.ports if pm.formal in ins}
        else:
            read |= svir.item_rw(it)[0]
    ports = {p.name for p in m.ports}
    return {s.name for s in m.signals
            if s.name not in ports and s.name not in read
            and not isinstance(s.t, svir.SvMem)
            and s.kind in ("comb", "reg", "star")}


def instance_count(case):
    n = {}
    for m in case.design.modules:
        for it in svir.walk_items(m.items):
            if isinstance(it, svir.SInst):
                n[it.module] = n.get(it.module, 0) + 1
    return n


class TestReduced(unittest.TestCase):
    """Tier S1R: most of the design is unobserved."""

    def test_observers(self):
        for seed in range(40):
            c = gen.generate(seed, "S1R")
            self.assertEqual(svir.errors(c), [], "seed %d" % seed)
            self.assertIn("obs:reduced", c.features)
            self.assertFalse(c.tb.observe.vcd)
            self.assertFalse(c.tb.observe.monitors)
            self.assertTrue(c.tb.observe.sampler and c.tb.observe.final)
            self.assertFalse([it for m in c.design.modules
                              for it in svir.walk_items(m.items)
                              if isinstance(it, svir.SMonitor)])
            self.assertGreaterEqual(len(c.tb.dump), 1)
            self.assertLessEqual(len(c.tb.dump), 6)

    def test_dump_names_exist(self):
        """Every dumped name is a net below dut: scope labels then the net."""
        for seed in range(40):
            c = gen.generate(seed, "S1R")
            mods = {m.name: m for m in c.design.modules}
            for name in c.tb.dump:
                *scopes, net = name.split(".")
                m = mods[c.design.top]
                for lab in scopes:
                    inst = next(it for it in m.items
                                if isinstance(it, svir.SInst)
                                and it.label == lab)
                    m = mods[inst.module]
                self.assertIn(net, {s.name for s in m.signals})
            tb = casefile.render(c)["tb.sv"]
            for name in c.tb.dump:
                self.assertIn('"FZ F dut.%s %%b", dut.%s' % (name, name), tb)

    def test_observed_in_run_info(self):
        c = gen.generate(3, "S1R")
        run_ = json.loads(casefile.render(c)["case.json"])["run"]
        self.assertEqual(run_["observers"], "reduced")
        for n in c.tb.dump:
            self.assertIn("fz_tb.dut." + n, run_["observed"])
        self.assertIn("fz_tb.clk", run_["observed"])

    def test_access_file(self):
        with_file = 0
        for seed in range(60):
            c = gen.generate(seed, "S1R")
            files = casefile.render(c)
            run_ = json.loads(files["case.json"])["run"]
            if c.tb.access:
                with_file += 1
                self.assertEqual(run_["access_file"], "access.txt")
                lines = [x for x in files["access.txt"].splitlines()
                         if not x.startswith("#")]
                self.assertEqual(lines, c.tb.access)
                for spec in c.tb.access:
                    g = spec.split(":", 1)[-1].lstrip("-")
                    self.assertTrue(g.startswith("fz_tb.dut"), spec)
            else:
                self.assertIsNone(run_["access_file"])
                self.assertNotIn("access.txt", files)
        self.assertTrue(10 < with_file < 55, with_file)

    def test_deterministic_and_cleanly_written(self):
        a = casefile.render(gen.generate(7, "S1R"))
        self.assertEqual(a, casefile.render(gen.generate(7, "S1R")))
        with tempfile.TemporaryDirectory() as d:
            casefile.write_case(gen.generate(7, "S1R"), d)
            case = caseio.load_case(d)
            self.assertFalse(case.waves)

    def test_default_tier_unchanged(self):
        """S1 never draws the new observer profile or the wdo profile and
        has no access file."""
        self.assertNotIn("wdo", [p for p, _ in gen_sv.PROFILE_WEIGHTS])
        for seed in range(60):
            c = gen.generate(seed, "S1")
            self.assertNotIn("obs:reduced", c.features)
            self.assertEqual(c.tb.access, [])
            self.assertNotIn("access.txt", casefile.render(c))
            for m in c.design.modules:
                self.assertEqual(m.params, [])


class TestWdo(unittest.TestCase):
    """Tier S1W: targets for whole-design optimisation."""

    def test_legal_round_trip_and_profile(self):
        for seed in range(40):
            c = gen.generate(seed, "S1W")
            self.assertEqual(c.profile, "wdo")
            self.assertEqual(svir.errors(c), [], "seed %d" % seed)
            files = casefile.render(c)
            c2 = ir.from_json(json.loads(files["case.json"])["ir"])
            self.assertEqual(c, c2)
            self.assertEqual(casefile.render(c2), files)

    def test_observers_weights(self):
        seen = set()
        for seed in range(60):
            seen |= {f for f in gen.generate(seed, "S1W").features
                     if f.startswith("obs:")}
        self.assertEqual(seen, {"obs:reduced", "obs:sparse", "obs:full"})

    def test_features(self):
        seen = set()
        for seed in range(50):
            seen |= set(gen.generate(seed, "S1W").features)
        for f in ("wdo-const", "wdo-param", "wdo-dead", "wdo-shared", "hier",
                  "genif"):
            self.assertIn(f, seen)

    def test_one_clock_domain(self):
        for seed in range(40):
            c = gen.generate(seed, "S1W")
            for m in c.design.modules:
                self.assertFalse({"clk2", "gclk", "cdiv"}
                                 & {p.name for p in m.ports}, seed)
            self.assertEqual([k.port for k in c.tb.clocks], ["clk"])

    def test_shared_bodies_differ_per_instance(self):
        shared = varying_params = varying_consts = 0
        for seed in range(40):
            c = gen.generate(seed, "S1W")
            counts = instance_count(c)
            for name, n in counts.items():
                if n < 2:
                    continue
                shared += 1
                insts = [it for m in c.design.modules
                         for it in svir.walk_items(m.items)
                         if isinstance(it, svir.SInst) and it.module == name]
                if len({tuple((x.name, x.value) for x in it.params)
                        for it in insts}) > 1:
                    varying_params += 1
                if len({tuple(pm.actual for pm in it.ports)
                        for it in insts}) > 1:
                    varying_consts += 1
        self.assertGreater(shared, 25)
        self.assertGreater(varying_params, 6)
        self.assertGreater(varying_consts, 12)

    def test_monitors_name_one_signal(self):
        """A monitor prints module.signal, so only a module with one
        instance in the whole design may have monitors."""
        checked = 0
        for seed in range(60):
            c = gen.generate(seed, "S1W")
            mods = {m.name: m for m in c.design.modules}
            mult = {c.design.top: 1}
            for m in reversed(c.design.modules):    # parents before children
                for it in svir.walk_items(m.items):
                    if isinstance(it, svir.SInst):
                        mult[it.module] = mult.get(it.module, 0) + \
                            mult.get(m.name, 0)
            for m in c.design.modules:
                mons = [it for it in svir.walk_items(m.items)
                        if isinstance(it, svir.SMonitor)]
                if mons:
                    checked += 1
                    self.assertEqual(mult[m.name], 1, (seed, m.name))
        self.assertGreater(checked, 10)

    def test_module_parameters(self):
        for seed in range(30):
            c = gen.generate(seed, "S1W")
            mods = {m.name: m for m in c.design.modules}
            self.assertTrue(all(m.params for m in c.design.modules))
            for m in c.design.modules:
                for it in svir.walk_items(m.items):
                    if isinstance(it, svir.SInst):
                        known = {p.name for p in mods[it.module].params}
                        self.assertLessEqual({p.name for p in it.params},
                                             known)
            dut = casefile.render(c)["dut.sv"]
            self.assertIn("#(parameter int par0 = ", dut)

    def test_constant_tie_offs(self):
        n = 0
        for seed in range(30):
            c = gen.generate(seed, "S1W")
            for m in c.design.modules:
                consts = {it.target.name for it in m.items
                          if isinstance(it, svir.SAssign)
                          and isinstance(it.value, svir.SConst)}
                for it in svir.walk_items(m.items):
                    if isinstance(it, svir.SInst):
                        n += sum(pm.actual in consts for pm in it.ports)
        self.assertGreater(n, 30)

    def test_dead_logic(self):
        """Nets nothing reads exist in most designs; a dumped net is an
        observer, so it does not count."""
        with_dead = 0
        for seed in range(30):
            c = gen.generate(seed, "S1W")
            mods = {m.name: m for m in c.design.modules}
            if any(unread_nets(m, mods) for m in c.design.modules):
                with_dead += 1
        self.assertGreater(with_dead, 22)

    def test_old_tiers_unaffected_by_new_profile(self):
        self.assertIn("wdo", gen_sv.PROFILES)
        self.assertNotIn("wdo", [p for p, _ in gen_sv.PROFILE_WEIGHTS])


class TestTimeZeroComb(unittest.TestCase):
    """Tier S1T: clock nets that an always_comb block drives at time zero
    and counters clocked by them."""

    def test_legal_deterministic_and_round_trip(self):
        for seed in range(60):
            c = gen.generate(seed, "S1T")
            self.assertEqual(c.tier, "S1T")
            self.assertIn("t0clk", c.features)
            self.assertEqual(svir.errors(c), [], "seed %d" % seed)
            files = casefile.render(gen.generate(seed, "S1T"))
            self.assertEqual(files, casefile.render(c))
            c2 = ir.from_json(json.loads(files["case.json"])["ir"])
            self.assertEqual(c, c2)

    def test_other_tiers_do_not_draw_it(self):
        self.assertIn("t0c", gen_sv.PROFILES)
        self.assertNotIn("t0c", [p for p, _ in gen_sv.PROFILE_WEIGHTS])
        for seed in range(30):
            self.assertNotIn("t0clk", gen.generate(seed, "S1").features)


class TestSva(unittest.TestCase):
    """Tier S1A and --sva / --assertions mode: clocked report processes,
    immediate assertions and concurrent SVA assertions."""

    def test_legal_deterministic_and_round_trip(self):
        for seed in range(60):
            c = gen.generate(seed, "S1A")
            self.assertEqual(c.tier, "S1A")
            self.assertEqual(svir.errors(c), [], "seed %d" % seed)
            files = casefile.render(c)
            self.assertEqual(files, casefile.render(gen.generate(seed, "S1A")))
            c2 = ir.from_json(json.loads(files["case.json"])["ir"])
            self.assertEqual(c, c2)
            self.assertEqual(casefile.render(c2), files)

    def test_sva_flag_on_s1_and_s1_unchanged(self):
        for seed in range(20):
            base = gen.generate(seed, "S1")
            with_sva = gen.generate(seed, "S1", sva=True)
            self.assertNotIn("sva", base.features)
            self.assertIn("sva", with_sva.features)
            self.assertEqual(svir.errors(with_sva), [], "seed %d" % seed)
            for m in base.design.modules:
                self.assertFalse(any(isinstance(it, svir.SAssertProp)
                                     for it in svir.walk_items(m.items)))
            self.assertTrue(any(isinstance(it, svir.SAssertProp)
                                for m in with_sva.design.modules
                                for it in svir.walk_items(m.items)))

    def test_feature_coverage(self):
        seen = set()
        for seed in range(80):
            seen |= set(gen.generate(seed, "S1A").features)
        for f in ("sva", "sva-report", "sva-const-false",
                  "sva-report-display", "sva-report-error",
                  "sva-report-rare", "sva-report-freq", "sva-report-case",
                  "sva-imm-ff", "sva-imm-comb", "sva-isunknown",
                  "sva-disable", "sva-prop", "sva-prop-inv", "sva-prop-ov",
                  "sva-prop-nov", "sva-prop-past", "sva-prop-rose",
                  "sva-prop-fell", "sva-prop-stable", "sva-prop-changed",
                  "sva-prop-seq"):
            self.assertIn(f, seen)

    def test_svafn_rejected_outside_concurrent_assert(self):
        c = gen.generate(0, "S1A")
        m = c.design.modules[0]
        sig = next(s for s in m.signals
                   if s.kind == "in" and isinstance(s.t, SvT) and s.name != "rst")
        bad_expr = svir.SSvaFn(SvT(1, False, True), "$rose",
                               SRef(sig.t, sig.name))
        m.items.append(SComb("bad_svafn", False, [],
                             [svir.SImmAssert(bad_expr, None, None)]))
        errs = svir.errors(c)
        self.assertTrue(any("outside concurrent assertion" in e for e in errs),
                        errs)
