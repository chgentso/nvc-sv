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
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import caseio, compare, run, vcd
from hdlfuzz.run import RunResult

REF = """\
FZ M 0 m0.s1 0000
FZ M 2 m0.s1 0001
FZ M 12 m0.s1 0011
FZ M 12 m0.s2 1x
FZ S 0 o0=0011 o1=1x
FZ F o0 0011
FZ END
** Note: 29ns+0: $finish called
   Initial procedure 'initial#1#2' at tb.sv:9
"""


def rr(name, text, outcome="ok", wave=None):
    return RunResult(name, outcome=outcome, text=text, wave=wave)


class TestFzLines(unittest.TestCase):
    def test_parse(self):
        ls = compare.fz_lines(REF)
        self.assertEqual(ls[0], ("M", "0 m0.s1 0000"))
        self.assertEqual(ls[-1], ("END", ""))
        self.assertEqual(len(ls), 7)

    def test_series_folds_time0_and_glitches(self):
        a = compare.sv_monitor_events(compare.fz_lines(REF))
        # other tool: missed the time-0 event, saw a glitch at 12
        b_text = REF.replace("FZ M 0 m0.s1 0000\n", "").replace(
            "FZ M 12 m0.s1 0011", "FZ M 12 m0.s1 0111\nFZ M 12 m0.s1 0011")
        b = compare.sv_monitor_events(compare.fz_lines(b_text))
        sa, sb = compare.sv_monitor_series(a, b)
        self.assertEqual(sa, sb)
        self.assertEqual(sa["m0.s1"], [(2, "0001"), (12, "0011")])

    def test_change_and_back_after_t0(self):
        a = compare.sv_monitor_events(compare.fz_lines(
            "FZ M 0 m0.s 0\nFZ M 5 m0.s 1\n"))
        b = compare.sv_monitor_events(compare.fz_lines(
            "FZ M 3 m0.s 0\nFZ M 5 m0.s 1\n"))
        sa, sb = compare.sv_monitor_series(a, b)
        self.assertEqual(sa, sb)

    def test_mask_2state(self):
        self.assertEqual(compare.mask_2state("1x0z", "1000"), ("10", "10"))
        self.assertEqual(compare.mask_2state("10", "100"), ("10", "100"))


class TestCompareFz(unittest.TestCase):
    def test_equal(self):
        self.assertIsNone(compare.compare_fz(rr("ref", REF),
                                             rr("icarus", REF)))

    def test_sample_value(self):
        d = compare.compare_fz(rr("ref", REF), rr("icarus", REF.replace(
            "FZ S 0 o0=0011", "FZ S 0 o0=0111")))
        self.assertEqual((d.level, d.what, d.kind), ("L2", "fz", "value"))
        self.assertEqual(d.signature(), "l2-fz/icarus-vs-ref/value/sample/vec")

    def test_monitor_value(self):
        d = compare.compare_fz(rr("ref", REF), rr("icarus", REF.replace(
            "FZ M 12 m0.s2 1x", "FZ M 12 m0.s2 10")))
        self.assertEqual(d.what, "monitor")
        self.assertIn(compare.RULE_LAST, d.rules)

    def test_two_state(self):
        other = REF.replace("o1=1x", "o1=10")
        self.assertIsNone(compare.compare_fz(rr("ref", REF),
                                             rr("verilator", other), True))
        other = REF.replace("o0=0011 o1=1x", "o0=0001 o1=10")
        d = compare.compare_fz(rr("ref", REF), rr("verilator", other), True)
        self.assertEqual(d.kind, "value")
        # before clean_from nothing is compared
        self.assertIsNone(compare.compare_fz(rr("ref", REF),
                                             rr("verilator", other), True,
                                             clean_from=1))

    def test_end_marker(self):
        d = compare.compare_fz(rr("ref", REF),
                               rr("icarus", REF.replace("FZ END\n", "")))
        self.assertEqual(d.shape, "end")


class TestWithinTime(unittest.TestCase):
    def test_order_only(self):
        b = REF.replace("FZ M 12 m0.s1 0011\nFZ M 12 m0.s2 1x",
                        "FZ M 12 m0.s2 1x\nFZ M 12 m0.s1 0011")
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", REF)),
                         "order-within-time")

    def test_glitch_and_time0(self):
        b = REF.replace("FZ M 0 m0.s1 0000\n", "").replace(
            "FZ M 2 m0.s1 0001", "FZ M 2 m0.s1 0101\nFZ M 2 m0.s1 0001")
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", REF)),
                         "glitch-within-time")

    def test_value_is_not_b(self):
        b = REF.replace("FZ M 12 m0.s1 0011", "FZ M 12 m0.s1 0111")
        self.assertIsNone(compare.sv_within_time(rr("default", b),
                                                 rr("ref", REF)))

    def test_case_level(self):
        b = REF.replace("FZ M 12 m0.s1 0011\nFZ M 12 m0.s2 1x",
                        "FZ M 12 m0.s2 1x\nFZ M 12 m0.s1 0011")
        v = compare.compare_case({"ref": rr("ref", REF),
                                  "default": rr("default", b)},
                                 meta={"lang": "sv"})
        self.assertEqual(v.signatures(True),
                         ["l1-report/islands-vs-ref/order-within-time/"
                          "plain:fz m #"])

    def test_report_delta(self):
        w = "** Warning: 85ns+%d: unique case violation: no item\n"
        a = REF + w % 1
        b = REF + w % 3
        v = compare.compare_case({"ref": rr("ref", b),
                                  "default": rr("default", a)},
                                 meta={"lang": "sv"})
        self.assertEqual(v.signatures(True)[0].split("/")[2],
                         "delta-within-time")
        c = REF + w.replace("85ns", "90ns") % 1
        v = compare.compare_case({"ref": rr("ref", b),
                                  "default": rr("default", c)},
                                 meta={"lang": "sv"})
        self.assertEqual(v.signatures(True)[0].split("/")[2], "time-shift")


STEPS = """\
FZ M 0 m0.s1 0000
** Warning: 0ms+1: priority case violation: no case item matches
FZ M 2 m0.s1 0001
FZ S 0 o0=0001
** Warning: 10ns+1: priority case violation: no case item matches
FZ M 10 m0.s1 0011
** Warning: 10ns+2: unique case violation: no case item matches
FZ S 1 o0=0011
FZ M 20 m0.s1 0111
FZ S 2 o0=0111
FZ END
** Note: 29ns+0: $finish called
"""

W10 = "** Warning: 10ns+1: priority case violation: no case item matches\n"
W20 = "** Warning: 20ns+1: priority case violation: no case item matches\n"


class TestPerTimeStep(unittest.TestCase):
    def cmp(self, a, b=STEPS):
        return compare.compare_reports_sv(rr("default", a), rr("ref", b))

    def case(self, a, b=STEPS):
        v = compare.compare_case({"ref": rr("ref", b),
                                  "default": rr("default", a)},
                                 meta={"lang": "sv"})
        return v.signatures(True)

    def test_equal(self):
        self.assertIsNone(self.cmp(STEPS))

    def test_order_and_delta_within_step(self):
        # the two warnings of 10 ns swapped, other deltas, and printed
        # after the sampler line of that step
        a = STEPS.replace(W10, "").replace(
            "** Warning: 10ns+2: unique", "** Warning: 10ns+1: unique")
        a = a.replace("FZ S 1 o0=0011\n", "FZ S 1 o0=0011\n" +
                      W10.replace("+1", "+3"))
        self.assertIsNone(self.cmp(a))
        sig = self.case(a)
        self.assertEqual(len(sig), 1)
        self.assertIn("within-time", sig[0])

    def test_extra_warning(self):
        # one more report in a later step shifts every line after it: the
        # difference is the extra record, not a sampler line
        a = STEPS.replace("FZ M 20 m0.s1 0111\n",
                          "FZ M 20 m0.s1 0111\n" + W20)
        d = self.cmp(a)
        self.assertEqual(d.kind, "extra-record")
        self.assertTrue(d.shape.startswith("warning:priority case"))
        self.assertIn("20000000fs", d.detail)
        self.assertIn(compare.RULE_SV_STEP, d.rules)
        sig = self.case(a)
        self.assertEqual(sig[0].split("/")[:3],
                         ["l1-report", "islands-vs-ref", "extra-record"])
        self.assertEqual(self.cmp(STEPS, a).kind, "missing-record")

    def test_time_shift(self):
        a = STEPS.replace(W10, "").replace("FZ M 20 m0.s1 0111\n",
                                           "FZ M 20 m0.s1 0111\n" + W20)
        self.assertEqual(self.cmp(a).kind, "time-shift")

    def test_text_change(self):
        a = STEPS.replace("10ns+2: unique case", "10ns+2: unique0 case")
        self.assertEqual(self.cmp(a).kind, "text-change")

    def test_sample_value(self):
        d = self.cmp(STEPS.replace("FZ S 1 o0=0011", "FZ S 1 o0=0010"))
        self.assertEqual(d.kind, "text-change")
        self.assertTrue(d.shape.startswith("plain:FZ S"))

    def test_monitor_glitch_and_value(self):
        # a change and change back inside one step may vanish
        a = STEPS.replace("FZ M 10 m0.s1 0011\n",
                          "FZ M 10 m0.s1 0010\nFZ M 10 m0.s1 0011\n")
        self.assertIsNone(self.cmp(a))
        d = self.cmp(STEPS.replace("FZ M 20 m0.s1 0111",
                                   "FZ M 20 m0.s1 0110"))
        self.assertEqual((d.what, d.kind), ("monitor", "value"))

    def test_monitor_glitch_from_initial_x(self):
        # no time-0 line: a change from the initial x and back inside one
        # step is a glitch, a change that stays is not
        a = STEPS + "FZ M 3 m0.s9 000\nFZ M 3 m0.s9 xxx\n"
        self.assertIsNone(self.cmp(a))
        d = self.cmp(STEPS + "FZ M 3 m0.s9 000\n")
        self.assertEqual((d.what, d.kind), ("monitor", "extra-signal"))


VCD_NVC = """\
$date x $end
$timescale 1fs $end
$scope module fz_tb $end
$var logic 4 ! a[3:0] $end
$upscope $end
$enddefinitions $end
#0
bxxxx !
#2000000
b0011 !
#5000000
b0111 !
"""

VCD_IV = """\
$timescale
  1ns
$end
$scope module fz_tb $end
$var reg 4 ! a [3:0] $end
$upscope $end
$enddefinitions $end
#0
b1111 !
#2
b11 !
#5
b111 !
"""


class TestVcdSv(unittest.TestCase):
    def write(self, d, name, text):
        p = os.path.join(d, name)
        with open(p, "w") as f:
            f.write(text)
        return p

    def test_timescale_and_names(self):
        with tempfile.TemporaryDirectory() as d:
            a = vcd.parse(self.write(d, "a.vcd", VCD_NVC))
            b = vcd.parse(self.write(d, "b.vcd", VCD_IV))
            self.assertEqual(list(a.events), ["fz_tb.a"])
            self.assertEqual(list(b.events), ["fz_tb.a"])
            self.assertEqual(b.events["fz_tb.a"][1], (2000000, "0011"))

    def test_cross_from_first_input(self):
        with tempfile.TemporaryDirectory() as d:
            ra = rr("ref", "", wave=self.write(d, "a.vcd", VCD_NVC))
            rb = rr("icarus", "", wave=self.write(d, "b.vcd", VCD_IV))
            dd, n = compare.compare_vcd_cross(ra, rb)
            self.assertIsNotNone(dd)            # differs at time 0
            dd, n = compare.compare_vcd_cross(ra, rb, start=2000000)
            self.assertIsNone(dd)
            self.assertEqual(n, 1)


class TestRunSv(unittest.TestCase):
    def test_configs(self):
        self.assertEqual(run.default_configs("sv"), run.DEFAULT_CONFIGS_SV)
        for n in ("svsim", "svsim_arm0", "svsim_2s0"):
            self.assertIn("sv_engine", run.CONFIGS[n].needs)
        self.assertIn(("NVC_ISLAND_SPEC_STRESS", "2"),
                      run.CONFIGS["stress"].run_env)

    def test_verilator_selection(self):
        b = object.__new__(run.Build)
        tools = run.Tools(b, verilator="/bin/false", verilator_every=3)
        c = caseio.Case(dir="/x", name="c1", lang="sv",
                        meta={"clean": True, "seed": 6})
        self.assertTrue(run.verilator_wanted(tools, c))
        c.meta["seed"] = 7
        self.assertFalse(run.verilator_wanted(tools, c))
        c.meta.update(seed=6, clean=False)
        self.assertFalse(run.verilator_wanted(tools, c))

    def test_sv_island_stats(self):
        text = ("ISLAND_MODULE fz_tb (WORK.FZ_TB#0): islands=0 procs=0/9 x\n"
                "ISLAND_MODULE m0 (WORK.M0#0): islands=1 procs=11/20 x\n"
                "ISLAND_MODULE m1 (WORK.M1#0): islands=2 procs=3/4 x\n")
        st = run.parse_island_stats(text, "WORK.FZ_TB.DUT")
        self.assertEqual((st["islands"], st["fused_procs"],
                          st["total_procs"]), (3, 14, 24))


if __name__ == "__main__":
    unittest.main()
