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
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import caseio, compare, run, svir, vcd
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
        """The run under test lost the time-0 event and a glitch of the
        reference: a glitch that vanished."""
        g = REF.replace("FZ M 2 m0.s1 0001",
                        "FZ M 2 m0.s1 0101\nFZ M 2 m0.s1 0001")
        b = REF.replace("FZ M 0 m0.s1 0000\n", "")
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", g)),
                         "glitch-within-time")
        # the other way round it is a glitch the reference did not have
        self.assertEqual(compare.sv_within_time(rr("default", g),
                                                rr("ref", REF)),
                         "extra-glitch-within-time")

    def test_reports_equal_per_time_step(self):
        """Two violation reports of one time step in the other order, in
        other delta cycles, with a monitor glitch of the reference:
        per-time-step equal."""
        u = "** Warning: 85ns+1: unique case violation: no item\n"
        p = "** Warning: 85ns+2: priority case violation: no item\n"
        a = REF.replace("FZ M 12 m0.s1 0011",
                        "FZ M 12 m0.s1 0111\nFZ M 12 m0.s1 0011") + u + p
        b = REF + p.replace("+2", "+0") + u.replace("+1", "+3")
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", a)),
                         "glitch-within-time")

    def test_reports_in_another_time_step_are_not_b(self):
        u = "** Warning: 85ns+1: unique case violation: no item\n"
        a = REF + u
        b = REF.replace("FZ M 12 m0.s1 0011",
                        "FZ M 12 m0.s1 0111\nFZ M 12 m0.s1 0011") + \
            u.replace("85ns", "95ns")
        self.assertIsNone(compare.sv_within_time(rr("default", b),
                                                 rr("ref", a)))
        # a report missing is not B either; a doubled one is not a glitch
        # that vanished
        c = REF.replace("FZ M 12 m0.s1 0011",
                        "FZ M 12 m0.s1 0111\nFZ M 12 m0.s1 0011")
        self.assertIsNone(compare.sv_within_time(rr("default", c),
                                                 rr("ref", a)))
        self.assertIsNone(compare.sv_within_time(rr("default", c + u + u),
                                                 rr("ref", a)))

    def test_glitch_cap_note_is_not_a_report(self):
        """The islands' note about more than 8 non-blocking glitches of a
        register in one time step is an engine limit, not a difference."""
        note = ("** Warning: 50ns+1: r0 was assigned more than 8 different "
                "values by non-blocking assignments in one time step: the "
                "events of the later ones are not reproduced, run with "
                "--rtl-islands=off for exact results\n")
        v = compare.compare_case({"ref": rr("ref", REF),
                                  "default": rr("default", REF + note)},
                                 meta={"lang": "sv"})
        self.assertEqual(v.signatures(True), [])

    def test_bit_monitor_glitch_from_start_value(self):
        """A monitored `bit` net starts at 0: a glitch of the reference at
        the first time step it settles back to 0 is no missing event; the
        same for a 4-state net is (it starts x)."""
        g = "FZ M 3 m0.b 0001\nFZ M 3 m0.b 0000\n"
        a, b = REF + g, REF
        meta = {"lang": "sv", "bit_monitors": ["m0.b"]}
        v = compare.compare_case({"ref": rr("ref", a),
                                  "default": rr("default", b)}, meta=meta)
        self.assertTrue(v.signatures(True) and all(
            "within-time" in s for s in v.signatures(True)))
        v = compare.compare_case({"ref": rr("ref", a),
                                  "default": rr("default", b)},
                                 meta={"lang": "sv"})
        self.assertTrue([s for s in v.signatures(True)
                         if "within-time" not in s])

    def test_bit_monitors_from_source(self):
        d = tempfile.mkdtemp()
        with open(os.path.join(d, "dut.sv"), "w") as f:
            f.write("module m0 (input logic clk, output bit [1:0] o1);\n"
                    "  bit signed [7:0] s5;\n  logic [3:0] s6;\n"
                    "  always @(o1) $display(\"FZ M %0d m0.o1 %b\", $time, o1);\n"
                    "  always @(s5) $display(\"FZ M %0d m0.s5 %b\", $time, s5);\n"
                    "  always @(s6) $display(\"FZ M %0d m0.s6 %b\", $time, s6);\n"
                    "endmodule\n")
        self.assertEqual(caseio.bit_monitors([os.path.join(d, "dut.sv")]),
                         ["m0.o1", "m0.s5"])

    GL85 = "FZ M 85 m0.s1 0111\nFZ M 85 m0.s1 0011\n"

    def test_report_repeats_are_class_b(self):
        """A violation report repeated per evaluation: same time steps, the
        run under test repeats less, and the monitors show the glitch."""
        u = "** Warning: 85ns+1: unique case violation: no item\n"
        a = REF + self.GL85 + u + u + u
        b = REF + u.replace("+1", "+2")
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", a)),
                         "reports-within-time")
        v = compare.compare_case({"ref": rr("ref", a),
                                  "default": rr("default", b)},
                                 meta={"lang": "sv"})
        self.assertEqual(v.signatures(True)[0].split("/")[2],
                         "reports-within-time")

    def test_report_repeats_need_a_glitch(self):
        u = "** Warning: 85ns+1: unique case violation: no item\n"
        # monitors exist and agree at 85 ns: the repeat has no witness
        a = REF + u + u
        b = REF + u
        self.assertIsNone(compare.sv_within_time(rr("default", b),
                                                 rr("ref", a)))
        # more repeats in the run under test than in the reference: with a
        # witness a glitch the reference did not have (own kind), without
        # one a difference
        a = REF + self.GL85 + u
        b = REF + u + u
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", a)),
                         "extra-reports-within-time")
        self.assertIsNone(compare.sv_within_time(rr("default", b),
                                                 rr("ref", REF + u)))
        # a glitch in another time step is no witness
        a = REF + self.GL85.replace("85", "75") + u + u
        b = REF + u
        self.assertIsNone(compare.sv_within_time(rr("default", b),
                                                 rr("ref", a)))

    def test_report_vanishes_with_its_glitch(self):
        u = "** Warning: 85ns+1: unique case violation: no item\n"
        a = REF + self.GL85 + u
        # the whole report is gone: the evaluation a transient caused
        self.assertEqual(compare.sv_within_time(rr("default", REF),
                                                rr("ref", a)),
                         "reports-within-time")
        # without the witness it is a missing report
        self.assertIsNone(compare.sv_within_time(rr("default", REF),
                                                 rr("ref", REF + u)))
        # a report of another kind never vanishes
        w = "** Warning: 85ns+1: something else\n"
        self.assertIsNone(compare.sv_within_time(
            rr("default", REF), rr("ref", REF + self.GL85 + w)))

    def test_initial_x_is_not_a_change(self):
        """A run that shows the unchanged initial x of a monitor (after a
        glitch) and one that is silent agree."""
        ref = REF
        cfg = REF.replace("FZ END", "FZ M 3 m1.q 000\nFZ M 3 m1.q xxx\nFZ END")
        a = compare.sv_monitor_events(compare.fz_lines(cfg))
        b = compare.sv_monitor_events(compare.fz_lines(ref))
        sa, sb = compare.sv_monitor_series(a, b)
        self.assertEqual(sa, sb)
        # but a first value that is not x is a change
        cfg = REF.replace("FZ END", "FZ M 3 m1.q 000\nFZ END")
        a = compare.sv_monitor_events(compare.fz_lines(cfg))
        sa, sb = compare.sv_monitor_series(a, b)
        self.assertNotEqual(sa, sb)

    def test_initial_z_is_not_a_change(self):
        """The same for the z of a net: a run that shows it after a glitch
        and one that is silent agree, a first value that is not z differs."""
        b = compare.sv_monitor_events(compare.fz_lines(REF))
        cfg = REF.replace("FZ END", "FZ M 3 m1.q zzz\nFZ M 3 m1.q 000\nFZ END")
        a = compare.sv_monitor_events(compare.fz_lines(cfg))
        sa, sb = compare.sv_monitor_series(a, b)
        self.assertNotEqual(sa, sb)
        cfg = REF.replace("FZ END", "FZ M 3 m1.q zzz\nFZ END")
        a = compare.sv_monitor_events(compare.fz_lines(cfg))
        sa, sb = compare.sv_monitor_series(a, b)
        self.assertEqual(sa, sb)

    def test_report_repeats_without_monitors_or_at_time0(self):
        u = "** Warning: %s+1: unique case violation: no item\n"
        sparse = "FZ S 0 o0=0011 o1=1x\nFZ F o0 0011\nFZ END\n"
        # sparse observer profile (no monitor lines): no evidence either way
        self.assertEqual(compare.sv_within_time(
            rr("default", sparse + u % "85ns"),
            rr("ref", sparse + (u % "85ns") * 2)), "reports-within-time")
        # time 0: the order of the initial evaluations is not defined
        a = REF + (u % "0ms") * 3
        b = REF + (u % "0ms") * 5
        self.assertEqual(compare.sv_within_time(rr("default", b),
                                                rr("ref", a)),
                         "reports-within-time")

    def test_only_violation_reports_may_repeat(self):
        w = "** Warning: 85ns+1: something else\n"
        a = REF + self.GL85 + w + w
        b = REF + w
        self.assertIsNone(compare.sv_within_time(rr("default", b),
                                                 rr("ref", a)))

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

    def test_two_state_initial_value(self):
        # a --2state net starts at 0 or at the value computed before time
        # 0, so its first event after a glitch of an input, with a value the
        # other run keeps from the start, is not a change (the configurations
        # of --2state end in 2s); a 4-state pair does not get this
        a = STEPS + "FZ M 3 m0.s9 001\n"
        ra, rb = rr("svsimisl2s", STEPS), rr("isl2s", a)
        self.assertIsNone(compare.compare_reports_sv(rb, ra))
        d = compare.compare_reports_sv(rr("default", a), rr("ref", STEPS))
        self.assertEqual((d.what, d.kind), ("monitor", "extra-signal"))
        # a change that stays is a difference in 2-state as well
        c = STEPS + "FZ M 3 m0.s9 001\nFZ M 25 m0.s9 010\n"
        d = compare.compare_reports_sv(rr("isl2s", c), ra)
        self.assertEqual((d.what, d.kind), ("monitor", "extra-signal"))
        # also the --2state-time0 configurations
        self.assertIsNone(compare.compare_reports_sv(rr("default2sn", a),
                                                     rr("ref2sn", STEPS)))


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


class TestSvsimEngine(unittest.TestCase):
    """An svsim configuration has to prove that it ran svsim."""

    def run_of(self, text, outcome="ok"):
        r = RunResult("svsim", outcome=outcome)
        r.svsim_run = True
        r.text = run.parse_svsim_stats(r, text)
        return r

    def test_stats_lines_are_removed_and_counted(self):
        r = self.run_of("FZ END\nSVSIM: WORK.A svsim (3 cones)\n"
                        "SVSIM-DESC: WORK.A procs=1/1\n"
                        "SVSIM: WORK.B islands (no cones)\nFZ S 1 x=1\n")
        self.assertEqual(r.text, "FZ END\nFZ S 1 x=1\n")
        self.assertEqual((r.engine, r.svsim_bodies, r.svsim_fallbacks),
                         ("svsim", 1, ("no cones",)))
        self.assertIsNone(compare.svsim_engine_difference(r))

    def test_no_body_taken(self):
        r = self.run_of("FZ END\nSVSIM: WORK.B islands (no cones)\n")
        self.assertEqual(r.engine, "islands")
        d = compare.svsim_engine_difference(r)
        self.assertEqual(d.signature(), "l0-svsim-not-used/svsim/no cones")
        r = self.run_of("FZ END\n")
        self.assertEqual(r.engine, "")
        self.assertEqual(compare.svsim_engine_difference(r).what,
                         "svsim-not-used")

    def test_strict_error(self):
        r = self.run_of("** Fatal: NVC_SVSIM_STRICT: --sv-engine=fast falls "
                        "back to RTL islands for the whole design (run "
                        "option)\n", "failure")
        d = compare.svsim_engine_difference(r)
        self.assertEqual(d.signature(), "l0-svsim-fallback/svsim/run option")

    def test_verdict(self):
        res = {"ref": rr("ref", REF),
               "svsim": self.run_of(REF + "SVSIM: WORK.A svsim (1 cones)\n")}
        v = compare.compare_case(res, meta={"lang": "sv"})
        self.assertEqual(v.diffs, [])
        self.assertEqual(v.info["svsim.svsim_bodies"], 1)
        res["svsim"] = self.run_of(REF + "SVSIM: WORK.A islands (generate "
                                   "body)\n")
        v = compare.compare_case(res, meta={"lang": "sv"})
        self.assertEqual(v.signatures(),
                         ["l0-svsim-not-used/svsim/generate body"])

    def test_campaign_summary(self):
        import json
        from hdlfuzz import campaign
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "cases.jsonl")
            recs = [
                {"info": {"svsim.svsim_bodies": 3}, "configs": {}},
                {"info": {"svsim.svsim_bodies": 0},
                 "configs": {"l0-svsim-not-used/svsim/no cones":
                             ["svsim"]}},
                {"info": {}, "configs": {
                    "l0-svsim-fallback/svsim/run option": ["svsim"]}},
            ]
            with open(path, "w") as f:
                for r in recs:
                    f.write(json.dumps(r) + "\n")
            u = campaign.svsim_use(path)
        self.assertEqual(u["svsim"], dict(runs=2, svsim=1, not_used=1,
                                          fallback=1, bodies=3))

    def test_configs_with_waves_or_plugins_need_them(self):
        # waveforms and plug-ins under svsim need a build that keeps svsim
        # with them (before V4 the whole design fell back to the islands)
        for n, c in run.CONFIGS.items():
            if "--sv-engine=fast" in c.elab_args:
                self.assertTrue(c.svsim, n)
            if c.svsim:
                self.assertIn("--sv-engine=fast", c.elab_args)
                if c.waves or c.probe:
                    self.assertIn("svsim_wave", c.needs, n)
        self.assertFalse(run.CONFIGS["svsim"].waves)
        self.assertTrue(run.CONFIGS["svsim_w"].waves)
        # the core engine is compared with a waveform too, and proves itself
        self.assertFalse(run.CONFIGS["core"].waves)
        self.assertTrue(run.CONFIGS["core_w"].waves)
        self.assertTrue(run.CONFIGS["core_w"].core)
        self.assertIn("--sv-engine=core", run.CONFIGS["core_w"].elab_args)
        self.assertEqual(run.expand_configs(["psv"]), ["pref", "psvsim"])


class TestCoreStats(unittest.TestCase):
    def test_parse_core_stats(self):
        res = run.RunResult("core_w")
        out = ("SVCORE-OPT: 1 regions optimised in 0.0ms: verts=1->1\n"
               "  opt-region[0] work.t.dut: verts=9->8\n"
               "FZ S 0 o0=01\n"
               "SVCORE-RT: regions=2 2s_share=100.0% comb=(2s=1)\n")
        text = run.parse_core_stats(res, out)
        self.assertEqual(text, "FZ S 0 o0=01\n")
        self.assertEqual((res.core_regions, res.engine), (2, "core"))
        res = run.RunResult("core_w")
        run.parse_core_stats(res, "SVCORE-SCHED: 0/1 regions ok\n")
        self.assertEqual((res.core_regions, res.engine), (0, "islands"))


class TestProbeGlitch(unittest.TestCase):
    REF = ("P 109 scan t.r0 x\n"
           "P 499 cbreg t.r0 ok\n"
           "P 510 cb t.r0 x\n"
           "P 570 cb t.r0 1\n"
           "P 590 cb t.r0 x\n"
           "P 600 get t.r0 x\n"
           "P digest 6 aaaa\n")

    def test_vanishing_glitch(self):
        # the callback at 510 reports x after x: a glitch inside the step
        run = "\n".join(l for l in self.REF.splitlines()
                        if not l.startswith(("P 510", "P digest"))) + \
            "\nP digest 5 bbbb\n"
        self.assertEqual(compare.probe_glitch_only(run, self.REF), "vanish")
        # a callback in a step where the reference has none is not
        self.assertIsNone(compare.probe_glitch_only(self.REF, run))
        # one more callback of a value the reference reports in the step
        more = self.REF.replace("P 570 cb t.r0 1\n",
                                "P 570 cb t.r0 1\nP 570 cb t.r0 1\n")
        self.assertEqual(compare.probe_glitch_only(more, self.REF), "extra")
        self.assertEqual(compare.probe_glitch_only(self.REF, self.REF),
                         "same")

    def test_value_change(self):
        # a callback value the reference never reported in that step
        run = self.REF.replace("P 570 cb t.r0 1", "P 570 cb t.r0 0")
        self.assertIsNone(compare.probe_glitch_only(run, self.REF))
        # a different read is never a glitch
        run = self.REF.replace("P 600 get t.r0 x", "P 600 get t.r0 0")
        self.assertIsNone(compare.probe_glitch_only(run, self.REF))


class TestRunSv(unittest.TestCase):
    def test_configs(self):
        self.assertEqual(run.default_configs("sv"), run.DEFAULT_CONFIGS_SV)
        for n in ("svsim", "svsim_arm0", "svsim_2s0", "svsim_2s1"):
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

    def test_islands_config(self):
        self.assertIn("islands", run.CONFIGS)
        self.assertIn("--sv-engine=islands", run.CONFIGS["islands"].elab_args)


class TestSvaMultisetCompare(unittest.TestCase):
    """Per-step multiset comparison of FZ R $display reports and SVA
    assertion errors: ignores delta suffix and same-step order, requires
    exact time, text and multiplicity."""

    BASE = (
        "FZ R 15 fz_tb.dut.rp0 rp0_0 1010\n"
        "** Error: 15ns+1: fz_tb.dut.ia0 ia0_fail\n"
        "   Always procedure 'always#10#2' at dut.sv:10\n"
        "** Error: 15ns+3: Assertion violation.\n"
        "    > dut.sv:105\n"
        "    |\n"
        "105 |   ap0: assert property (@(posedge clk) a);\n"
        "    |        ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^\n"
        "FZ R 15 fz_tb.dut.rp1 rp1_0\n"
        "FZ S 0 o0=0001\n"
        "FZ F o0 0001\n"
        "FZ END\n"
        "** Note: 29ns+0: $finish called\n"
    )

    def test_same_step_order_and_delta_match(self):
        # Swap order of FZ R and Error lines at 15ns and shift delta +3 -> +1
        reordered = (
            "FZ R 15 fz_tb.dut.rp1 rp1_0\n"
            "** Error: 15ns+1: Assertion violation.\n"
            "    > dut.sv:105\n"
            "    |\n"
            "105 |   ap0: assert property (@(posedge clk) a);\n"
            "    |        ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^\n"
            "FZ R 15 fz_tb.dut.rp0 rp0_0 1010\n"
            "** Error: 15ns+2: fz_tb.dut.ia0 ia0_fail\n"
            "   Always procedure 'always#10#2' at dut.sv:10\n"
            "FZ S 0 o0=0001\n"
            "FZ F o0 0001\n"
            "FZ END\n"
            "** Note: 29ns+0: $finish called\n"
        )
        self.assertIsNone(compare.compare_reports_sv(
            rr("islands", reordered, "failure"),
            rr("ref", self.BASE, "failure")))
        v = compare.compare_case({
            "ref": rr("ref", self.BASE, "failure"),
            "islands": rr("islands", reordered, "failure"),
        }, meta={"lang": "sv"})
        self.assertTrue(all("within-time" in s for s in v.signatures(True)),
                        v.signatures(True))

    def test_missing_display_report_is_class_a(self):
        dropped = self.BASE.replace("FZ R 15 fz_tb.dut.rp1 rp1_0\n", "")
        d = compare.compare_reports_sv(
            rr("islands", dropped, "failure"),
            rr("ref", self.BASE, "failure"))
        self.assertIsNotNone(d)
        self.assertEqual(d.kind, "missing-record")
        self.assertIn("15000000fs", d.detail)

    def test_time_shifted_display_report_is_class_a(self):
        shifted = self.BASE.replace("FZ R 15 fz_tb.dut.rp1 rp1_0",
                                    "FZ R 25 fz_tb.dut.rp1 rp1_0")
        d = compare.compare_reports_sv(
            rr("islands", shifted, "failure"),
            rr("ref", self.BASE, "failure"))
        self.assertIsNotNone(d)
        self.assertEqual(d.kind, "time-shift")

    def test_duplicate_error_in_same_step_is_class_a(self):
        dup = self.BASE.replace(
            "** Error: 15ns+1: fz_tb.dut.ia0 ia0_fail\n"
            "   Always procedure 'always#10#2' at dut.sv:10\n",
            ("** Error: 15ns+1: fz_tb.dut.ia0 ia0_fail\n"
             "   Always procedure 'always#10#2' at dut.sv:10\n") * 2)
        d = compare.compare_reports_sv(
            rr("islands", dup, "failure"),
            rr("ref", self.BASE, "failure"))
        self.assertIsNotNone(d)
        self.assertEqual(d.kind, "extra-record")

    def test_svsim_not_used_checked_on_failure_outcome(self):
        r = RunResult("svsim", outcome="failure", text="FZ END\n")
        r.svsim_run = True
        r.engine = "islands"
        r.svsim_fallbacks = ("no cones",)
        d = compare.svsim_engine_difference(r)
        self.assertIsNotNone(d)
        self.assertEqual(d.what, "svsim-not-used")


def _glitch_design(writes=3, star=True, across=True):
    """m2: `always @*` writing s3 `writes` times (blocking); m3: a reader
    of its input i0 (`always @*` if star, else always_comb).  across=False
    puts the reader in m2 itself, reading s3 directly."""
    v4, v2 = svir.vec(4), svir.vec(2)
    asg = [svir.SAsg(svir.SRef(v4, "s3"), svir.SConst(v4, "0000")),
           svir.SAsg(svir.SRef(v4, "s3"), svir.SRef(v2, "i2")),
           svir.SAsg(svir.SRef(v4, "s3"), svir.SRef(v4, "r3"))][-writes:]
    rd = svir.SComb("p0", star, [], [svir.SAsg(
        svir.SRef(v4, "s0"), svir.SConst(v4, "0000"), nba=True),
        svir.SIf(svir.SRef(v4, "i0" if across else "s3"), [], None)])
    m3 = svir.SModule("m3", [svir.SPort("i0", "in", v4),
                             svir.SPort("o", "out", v4)], [], [], [], [rd])
    items = [svir.SComb("p1", True, [], asg)]
    if across:
        items.append(svir.SInst("u0", "m3", [svir.SPMap("i0", "s3"),
                                             svir.SPMap("o", "o")]))
    else:
        items.append(rd)
    m2 = svir.SModule("m2", [svir.SPort("i2", "in", v2),
                             svir.SPort("o", "out", v4)], [], [], [], items)
    return svir.SvCase(1, 343, "S1", "", [], False,
                       svir.SDesign("m2", [m3, m2]), None)


class TestPortGlitch(unittest.TestCase):
    """LRM 23.3.3 / 4.9.1: a port is a continuous assignment; a variable
    that changes and changes back inside one execution of a process may or
    may not pass the transient value to the other side (LRM 4.7).  An
    `always @*` that reads the sink is woken in one legal execution only
    and its first run leaves state (fuzz S1 seed 343)."""

    def test_readers(self):
        self.assertEqual(svir.port_glitch_readers(_glitch_design()),
                         ["m3.p0"])
        # one write: no transient value
        self.assertEqual(svir.port_glitch_readers(_glitch_design(1)), [])
        # always_comb ran at time 0: a wake recomputes the same values
        self.assertEqual(svir.port_glitch_readers(
            _glitch_design(star=False)), [])
        # no port in between: the event on s3 must wake the reader
        self.assertEqual(svir.port_glitch_readers(
            _glitch_design(across=False)), [])

    TXT = "FZ M 2 m3.s0 0000\nFZ S 0 o=0000\nFZ F o 0000\nFZ END\n"

    def _cmp(self, ref, res, readers=("m3.p0",)):
        return compare.compare_case(
            {"ref": rr("ref", ref), "default": rr("default", res)},
            meta={"lang": "sv", "port_glitch": list(readers)})

    def test_reader_not_woken_is_class_b(self):
        res = "FZ S 0 o=xxxx\nFZ F o xxxx\nFZ END\n"
        v = self._cmp(self.TXT, res)
        sigs = v.signatures(True)
        self.assertTrue(sigs)
        self.assertTrue(all(s.endswith("/port-glitch-within-time")
                            for s in sigs), sigs)
        self.assertIn(compare.RULE_PORT_GLITCH, v.diffs[0].rules)
        # the same without the structural fact is class A
        v = self._cmp(self.TXT, res, ())
        self.assertTrue([s for s in v.signatures(True)
                         if "within-time" not in s])

    def test_other_value_is_class_a(self):
        """A 0/1 value where the reference has another one, or a value
        where the reference has x, is not explained by a reader that has
        not run."""
        for res in ("FZ M 2 m3.s0 0000\nFZ S 0 o=0001\nFZ F o 0000\n"
                    "FZ END\n",
                    "FZ M 2 m3.s0 0000\nFZ S 0 o=0000\nFZ F o 0000\n",
                    "FZ M 2 m3.s0 0000\nFZ M 4 m3.s0 0001\n"
                    "FZ S 0 o=0000\nFZ F o 0000\nFZ END\n"):
            v = self._cmp(self.TXT, res)
            self.assertTrue([s for s in v.signatures(True)
                             if "within-time" not in s], res)
        v = self._cmp(self.TXT.replace("o=0000", "o=xxxx"), self.TXT)
        self.assertTrue([s for s in v.signatures(True)
                         if "within-time" not in s])

    def test_x_covered(self):
        self.assertTrue(compare._x_covered("x1x0", "0100"))
        self.assertTrue(compare._x_covered(None, None))
        self.assertTrue(compare._x_covered("xx", None))
        self.assertFalse(compare._x_covered("01", None))
        self.assertFalse(compare._x_covered("0x", "1x"))
        self.assertFalse(compare._x_covered("0", "00"))

    def test_fact_from_case_json(self):
        d = tempfile.mkdtemp()
        from hdlfuzz import casefile, ir
        doc = {"format": 1, "run": {"lang": "sv", "files": ["dut.sv"]},
               "ir": ir.to_json(_glitch_design())}
        with open(os.path.join(d, "dut.sv"), "w") as f:
            f.write("module m2; endmodule\n")
        with open(os.path.join(d, "case.json"), "w") as f:
            f.write(casefile.dumps(doc))
        self.assertEqual(caseio.load_case(d).meta["port_glitch"], ["m3.p0"])

    def test_note_indent_follows_the_line_number_width(self):
        a = ("** Error: 5ns+0: boom\n     > dut.sv:99\n     |\n"
             "  99 |     $hold(a);\n     |\n     = Note: instance ':t:u'\n")
        b = a.replace("dut.sv:99", "baked.sv:1014").replace(
            "  99 |", "1014 |").replace("     = Note", "      = Note")
        self.assertEqual(compare.parse_nvc(a)[-1].msg.splitlines()[-1],
                         compare.parse_nvc(b)[-1].msg.splitlines()[-1])


if __name__ == "__main__":
    unittest.main()
