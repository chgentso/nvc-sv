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

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import casefile, gen, gen_sdf, svir


class TestTables(unittest.TestCase):
    """1800-2017 Tables 30-2 and 30-3, written down independently"""

    def test_one_value(self):
        self.assertEqual(gen_sdf.expand([7]), [7] * 12)

    def test_two_values(self):
        # rise fall: 01 10 0z z1 1z z0 | 0x x1 1x x0 xz zx
        self.assertEqual(gen_sdf.expand([2, 3]),
                         [2, 3, 2, 2, 3, 3, 2, 2, 3, 3, 3, 2])

    def test_three_values(self):
        # rise fall turn-off
        self.assertEqual(gen_sdf.expand([2, 3, 1]),
                         [2, 3, 1, 2, 1, 3, 1, 2, 1, 3, 1, 2])

    def test_six_values(self):
        self.assertEqual(gen_sdf.expand([1, 2, 3, 4, 5, 6]),
                         [1, 2, 3, 4, 5, 6, 1, 4, 2, 6, 5, 4])

    def test_missing_values_keep_the_old_one(self):
        out = gen_sdf.expand([5, None])
        self.assertEqual(out[gen_sdf.T01], 5)
        self.assertIsNone(out[gen_sdf.T10])
        self.assertIsNone(out[gen_sdf.T1X])
        self.assertEqual(out[gen_sdf.T0X], 5)


class TestGen(unittest.TestCase):
    def test_tiers_legal_and_deterministic(self):
        for tier in ("S1D", "S1E", "S1C"):
            for seed in range(25):
                case = gen.generate(seed, tier=tier)
                svir.check(case)
                self.assertEqual(case.tier, tier)
                a = casefile.render(case)
                b = casefile.render(gen.generate(seed, tier=tier))
                self.assertEqual(a, b)
                for name in ("sdf.sdf", "baked.sv", "records.gold"):
                    self.assertIn(name, a)

    def test_every_cell_of_the_netlist_is_covered(self):
        """gen_nl emits no cell with module paths that gen_sdf does not know
        (its paths, checks, baked literals and records), and the baked
        design defines every module it instantiates"""
        import re
        from hdlfuzz import gen_nl
        for m in re.findall(r"^module (fz_\w+)", gen_nl.CELLS_P, re.M):
            self.assertIn(m, gen_sdf.CELLS, m)
        for tier in ("S1D", "S1E", "S1C"):
            for seed in range(120):
                files = casefile.render(gen.generate(seed, tier=tier))
                for name in ("baked.sv", "dut.sv"):
                    text = files[name]
                    defined = set(re.findall(r"^module (\w+)", text, re.M))
                    used = set(re.findall(r"^  (fz_\w+) (?:#\(.*?\) )?\w+ \(\n",
                                          text, re.M))
                    self.assertEqual(used - defined, set(),
                                     "%s seed %d %s" % (tier, seed, name))

    def test_baked_replaces_annotated_cells(self):
        text = casefile.render(gen.generate(2, tier="S1D"))
        self.assertIn("_b0", text["baked.sv"])
        self.assertNotIn("_b0", text["dut.sv"])
        self.assertIn("(IOPATH", text["sdf.sdf"])
        self.assertTrue(text["records.gold"].startswith("I W.fz_tb.dut."))

    def test_tier_features(self):
        sdf = "".join(casefile.render(gen.generate(s, tier="S1E"))["sdf.sdf"]
                      for s in range(30))
        for word in ("(PORT ", "(INTERCONNECT ", "(NETDELAY ", "(DEVICE "):
            self.assertIn(word, sdf)
        sdf = "".join(casefile.render(gen.generate(s, tier="S1D"))["sdf.sdf"]
                      for s in range(30))
        for word in ("(COND ", "(CONDELSE ", "(PATHPULSE ",
                     "(PATHPULSEPERCENT ", "(INCREMENT ", "(INSTANCE *)"):
            self.assertIn(word, sdf)
        sdf = "".join(casefile.render(gen.generate(s, tier="S1C"))["sdf.sdf"]
                      for s in range(30))
        for word in ("(SETUPHOLD ", "(RECREM ", "(WIDTH ", "(PERIOD ",
                     "(SKEW ", "(SETUP ", "(HOLD ", "(RECOVERY ",
                     "(REMOVAL "):
            self.assertIn(word, sdf)


class TestBaked(unittest.TestCase):
    def test_net_buffer_wires_are_unique(self):
        import re
        for seed in range(60):
            text = casefile.render(gen.generate(seed, tier="S1E"))["baked.sv"]
            wires = re.findall(r"^  wire (\w+__ic\d+);", text, re.M)
            self.assertEqual(len(wires), len(set(wires)))
        self.assertIn("__ic", "".join(
            casefile.render(gen.generate(s, tier="S1E"))["baked.sv"]
            for s in range(10)))

    def test_netlist_is_in_picoseconds(self):
        text = casefile.render(gen.generate(2, tier="S1D"))
        import re
        for name in ("dut.sv", "baked.sv"):
            self.assertTrue(re.search(r"`timescale 1ps/1ps\n\s*module m0 \(",
                                      text[name]) or re.search(
                r"`timescale 1ps/1ps\n(?:`timescale[^\n]*\n)?\s*module m0 \(",
                text[name]), name)

    def test_seeded_bugs_change_the_files(self):
        seed = 2
        good = casefile.render(gen.generate(seed, tier="S1D"))
        old = os.environ.get("HDLFUZZ_SDF_BUG")
        try:
            os.environ["HDLFUZZ_SDF_BUG"] = "records-swap01"
            rec = casefile.render(gen.generate(seed, tier="S1D"))
            os.environ["HDLFUZZ_SDF_BUG"] = "baked-swap01"
            bak = casefile.render(gen.generate(seed, tier="S1D"))
        finally:
            if old is None:
                os.environ.pop("HDLFUZZ_SDF_BUG", None)
            else:
                os.environ["HDLFUZZ_SDF_BUG"] = old
        self.assertNotEqual(good["records.gold"], rec["records.gold"])
        self.assertEqual(good["baked.sv"], rec["baked.sv"])
        self.assertNotEqual(good["baked.sv"], bak["baked.sv"])
        self.assertEqual(good["records.gold"], bak["records.gold"])
        self.assertEqual(good["sdf.sdf"], rec["sdf.sdf"])


class TestProfile(unittest.TestCase):
    def test_short_delay_lists(self):
        self.assertEqual(gen_sdf.short(gen_sdf.expand([2, 3])), [2, 3])
        self.assertEqual(gen_sdf.short(gen_sdf.expand([5])), [5])
        self.assertEqual(gen_sdf.short(gen_sdf.expand([2, 3, 1])), [2, 3, 1])
        v = gen_sdf.expand([2, 3, 1])
        v[gen_sdf.TX1] += 50
        self.assertEqual(len(gen_sdf.short(v)), 12)

    def test_icarus_profile_keeps_to_what_icarus_applies(self):
        import re
        old = os.environ.get("HDLFUZZ_SDF_PROFILE")
        os.environ["HDLFUZZ_SDF_PROFILE"] = "icarus"
        try:
            text = ""
            for tier in ("S1D", "S1E"):
                for seed in range(30):
                    text += casefile.render(gen.generate(seed, tier=tier))[
                        "sdf.sdf"]
        finally:
            if old is None:
                os.environ.pop("HDLFUZZ_SDF_PROFILE", None)
            else:
                os.environ["HDLFUZZ_SDF_PROFILE"] = old
        self.assertIn("(IOPATH", text)
        self.assertIn("(INTERCONNECT", text)
        for word in ("INCREMENT", "CONDELSE", "PATHPULSE", "(DEVICE", "(PORT ",
                     "NETDELAY", "(INSTANCE *)", "(01 ", "(10 "):
            self.assertNotIn(word, text)
        self.assertIsNone(re.search(r"IOPATH [^\n]*\(\)", text))

class TestChecks(unittest.TestCase):
    """S1C: boundary limits, zero limits, conditions, many instances"""

    def test_nominal_offsets(self):
        items = [
            svir.SInst("a", "fz_dff", [svir.SPMap("q", "q1"),
                                       svir.SPMap("c", "clk")],
                       [svir.SLParam("dq", 500), svir.SLParam("is_c_inv", 1)]),
            svir.SInst("b", "fz_bufd", [svir.SPMap("o", "b1"),
                                        svir.SPMap("i", "q1")],
                       [svir.SLParam("d", 300)]),
            svir.SInst("c", "fz_dffk", [svir.SPMap("q", "q2"),
                                        svir.SPMap("c", "clk")]),
            svir.SInst("d", "fz_dffn", [svir.SPMap("q", "q3"),
                                        svir.SPMap("c", "clk")]),
        ]
        off = gen_sdf.nominal_offsets(items)
        self.assertEqual(off["q1"], ("n", 500))
        self.assertEqual(off["b1"], ("n", 800))
        self.assertEqual(off["q2"], ("p", 50))
        self.assertNotIn("q3", off)

    def test_cells_and_instance_counts(self):
        seen = {"fz_dffm": 0, "fz_dffz": 0}
        most = 0
        for seed in range(60):
            case = gen.generate(seed, tier="S1C")
            svir.check(case)
            top = [m for m in case.design.modules if m.name == "m0"][0]
            mods = [i.module for i in top.items
                    if isinstance(i, svir.SInst)]
            for m in seen:
                seen[m] += mods.count(m)
            most = max(most, max(mods.count(m) for m in gen_sdf.CHECK_CELLS))
        for m, n in seen.items():
            self.assertGreater(n, 40, m)
        self.assertGreaterEqual(most, 5)

    def test_zero_limits_and_conditions_in_the_netlist(self):
        text = gen_sdf.library_text(("fz_dffz", "fz_dffm"))
        self.assertIn("$setuphold(posedge c, d, 0, 0, n2);", text)
        self.assertIn("$recrem(negedge r, posedge c, 0, 0, n5);", text)
        self.assertIn("$width(negedge c, 0, 0, n6);", text)
        self.assertIn("$setuphold(negedge c, d &&& ce, 0.2, 0.1, n0);", text)
        self.assertIn("$setup(d, posedge c &&& ce, 0.15, n3);", text)
        self.assertIn("always @(n0) q_r <= 1'bx;", text)

    def test_boundary_limits(self):
        """Limits one picosecond either side of the distance of the data
        events appear, and the 10 ns / 20 ns limits of width and period"""
        hits = 0
        for seed in range(80):
            case = gen.generate(seed, tier="S1C")
            sdf = casefile.render(case)["sdf.sdf"]
            hits += ("(9.999)" in sdf or "(10.001)" in sdf
                     or "(19.999)" in sdf or "(20.001)" in sdf)
        self.assertGreater(hits, 3)
        # every distance is covered: the same instance has a limit
        # equal to the distance of its data
        eq = 0
        for seed in range(80):
            case = gen.generate(seed, tier="S1C")
            g = gen_sdf.Gen(case)
            for label, it in g.cells.items():
                if it.module not in ("fz_dffk", "fz_dffm"):
                    continue
                I = g.inst(label)
                pm = {p.formal: p.actual for p in it.ports}
                if pm["d"] not in g.off:
                    continue
                chk = I.cell.checks[0] if it.module == "fz_dffm" \
                    else I.cell.checks[1]
                for _ in range(20):
                    v = g.boundary(I, chk, "HOLD") if chk.kind == "hold" \
                        else None
                    if v:
                        o = g.off[pm["d"]]
                        d = o[1] if o[0] == "p" else 10000 + o[1]
                        eq += abs(v[0][0] - d) <= 1
        self.assertGreater(eq, 3)

class TestStages(unittest.TestCase):
    """S1D/S1E/S1P shapes for hosted path and net stages (M2)"""

    def test_near_pairs(self):
        near = 0
        for tier in ("S1D", "S1E"):
            for seed in range(30):
                case = gen.generate(seed, tier=tier)
                g = gen_sdf.Gen(case)
                near += bool(g.near)
        self.assertGreater(near, 40)
        for seed in range(30):
            top = gen.generate(seed, tier="S1P").design.modules[-1]
            dffs = [i for i in top.items if isinstance(i, svir.SInst)
                    and i.module == "fz_dff"]
            offs = gen_sdf.nominal_offsets(top.items)
            self.assertTrue(offs)

    def test_multi_source_nets(self):
        multi = 0
        for seed in range(40):
            case = gen.generate(seed, tier="S1E")
            g = gen_sdf.Gen(case)
            if any(len(v) > 1 for v in g.drvs.values()):
                multi += 1
            sdf = casefile.render(case)["sdf.sdf"]
            if "msrc/a/o" in sdf.replace(".", "/") and \
               "msrc/b/o" in sdf.replace(".", "/"):
                multi += 100
        self.assertGreater(multi, 300)

    def test_glitching_driver_into_net_stage(self):
        # the outputs of the glitching cell are INTERCONNECT sources and its
        # input is never a load; no zero delay on cells it drives
        seen = 0
        for seed in range(60):
            case = gen.generate(seed, tier="S1E")
            g = gen_sdf.Gen(case)
            for nm, drv in g.drv.items():
                if drv[1] in ("g_pulse", "g_dbl", "y"):
                    seen += 1
            for label, port, net in g.load_ports():
                self.assertNotIn(port, ("g_pulse", "g_dbl", "y"))
        self.assertGreater(seen, 40)

    def test_equal_and_zero_net_delays(self):
        import re
        from collections import Counter
        equal = zero = 0
        for seed in range(80):
            sdf = casefile.render(gen.generate(seed, tier="S1E"))["sdf.sdf"]
            recs = re.findall(r"\((?:INTERCONNECT \S+ \S+|PORT \S+|NETDELAY \S+)"
                              r" ((?:\([^()]*\) ?)+)\)", sdf)
            if recs and Counter(recs).most_common(1)[0][1] >= 3:
                equal += 1
            zero += any("(0)" in r for r in recs)
        self.assertGreater(equal, 5)
        self.assertGreater(zero, 5)

    def test_hostoff_configs(self):
        from hdlfuzz import run
        for n in ("sdf_hostoff", "bk_hostoff"):
            c = run.CONFIGS[n]
            self.assertIn(("NVC_SVSIM_STAGE", "0"), c.run_env)
            self.assertIn("--sv-engine=fast", c.elab_args)


if __name__ == "__main__":
    unittest.main()
