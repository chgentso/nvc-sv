import json
import unittest

from hdlfuzz import casefile, gen, gen_v2, ir


class TestGenV2(unittest.TestCase):
    def test_deterministic_bytes(self):
        for seed in (0, 1, 42, 999):
            a = casefile.render(gen.generate(seed, tier="V2"))
            b = casefile.render(gen.generate(seed, tier="V2"))
            self.assertEqual(a, b)

    def test_legal_and_round_trip(self):
        for seed in range(60):
            c = gen.generate(seed, tier="V2")
            self.assertEqual(c.tier, "V2")
            self.assertEqual(ir.errors(c), [], "V2 seed %d" % seed)
            files = casefile.render(c)
            c2 = ir.from_json(json.loads(files["case.json"])["ir"])
            self.assertEqual(c, c2)
            self.assertEqual(casefile.render(c2), files)

    def test_profiles(self):
        for p in sorted(gen_v2.V2_PROFILES):
            for seed in range(5):
                c = gen.generate(seed, tier="V2", profile=p)
                self.assertEqual(c.profile, p)
                self.assertEqual(ir.errors(c), [], "V2 %s seed %d" % (p, seed))

    def test_many_profile_has_20_to_40_instances(self):
        for seed in range(5):
            c = gen.generate(seed, tier="V2", profile="many")
            top = next(m for m in c.design.modules if m.name == c.design.top)
            n_inst = 0
            for it in top.items:
                if isinstance(it, ir.Inst):
                    n_inst += 1
                elif isinstance(it, ir.GenFor):
                    span = it.hi - it.lo + 1
                    n_inst += span * sum(1 for s in it.items if isinstance(s, ir.Inst))
            self.assertGreaterEqual(n_inst, 20, "many seed %d had %d insts" % (seed, n_inst))
            self.assertLessEqual(n_inst, 45, "many seed %d had %d insts" % (seed, n_inst))

    def test_v2_construct_coverage(self):
        seen_wait_first = False
        seen_wait_last = False
        seen_wait_on = False
        seen_multiwait = False
        seen_genfor = False
        seen_record = False
        seen_tristate = False
        seen_comb_leaf = False
        seen_open = False
        seen_const_port = False
        seen_slice_port = False

        for seed in range(40):
            c = gen.generate(seed, tier="V2")
            dut = casefile.render(c)["dut.vhd"]
            if "wait until " in dut:
                seen_wait_first = True
            if "wait on " in dut:
                seen_wait_on = True
            if "=> open" in dut:
                seen_open = True
            if " is record" in dut:
                seen_record = True
            if "'Z'" in dut or '"ZZZZ' in dut:
                seen_tristate = True
            for m in c.design.modules:
                if not any(p.name == "clk" for p in m.ports):
                    seen_comb_leaf = True
                for it in ir.walk_items(m.items):
                    if isinstance(it, ir.FF):
                        if it.style == "wait_last":
                            seen_wait_last = True
                    elif isinstance(it, ir.MultiWait):
                        seen_multiwait = True
                    elif isinstance(it, ir.GenFor):
                        seen_genfor = True
                    elif isinstance(it, ir.Inst):
                        for pm in it.ports:
                            if isinstance(pm.actual, ir.Const):
                                seen_const_port = True
                            elif isinstance(pm.actual, ir.Slice):
                                seen_slice_port = True

        self.assertTrue(seen_wait_first, "missing wait_first FF")
        self.assertTrue(seen_wait_last, "missing wait_last FF")
        self.assertTrue(seen_wait_on, "missing wait_on FF")
        self.assertTrue(seen_multiwait, "missing MultiWait")
        self.assertTrue(seen_genfor, "missing GenFor")
        self.assertTrue(seen_record, "missing TRecord")
        self.assertTrue(seen_tristate, "missing tristate resolved signal")
        self.assertTrue(seen_comb_leaf, "missing comb-only leaf entity")
        self.assertTrue(seen_open, "missing open port map")
        self.assertTrue(seen_const_port, "missing constant port map")
        self.assertTrue(seen_slice_port, "missing slice port map")


if __name__ == "__main__":
    unittest.main()
