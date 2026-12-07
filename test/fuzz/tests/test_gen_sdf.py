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


if __name__ == "__main__":
    unittest.main()
