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

import json
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import casefile, gen, gen_nl, ir, svir


class TestGenNl(unittest.TestCase):
    def test_deterministic_bytes(self):
        for seed in (0, 1, 777, 2 ** 63 + 5):
            a = casefile.render(gen_nl.generate(seed))
            b = casefile.render(gen.generate(seed, tier="S1N"))
            self.assertEqual(a, b)

    def test_legal_and_round_trip(self):
        for seed in range(40):
            case = gen.generate(seed, tier="S1N")
            svir.check(case)
            back = ir.from_json(json.loads(json.dumps(ir.to_json(case))))
            self.assertEqual(casefile.render(back), casefile.render(case))

    def test_paths_tier(self):
        for seed in range(40):
            case = gen.generate(seed, tier="S1P")
            svir.check(case)
            self.assertEqual(case.tier, "S1P")
        for seed in range(20):
            case = gen.generate(seed, tier="S1Q")
            svir.check(case)
            self.assertEqual(case.tier, "S1Q")
        text = casefile.render(gen.generate(3, tier="S1P"))
        self.assertIn("ifnone (i0 => o)", text["dut.sv"])
        self.assertIn("(posedge c => (q : d))", text["dut.sv"])
        plain = casefile.render(gen.generate(3, tier="S1N"))
        self.assertNotIn("fz_lut2p", plain["dut.sv"])

        # Both S1P and S1Q exercise UDP latch outputs feeding module-path cells
        for tier in ("S1P", "S1Q"):
            hits = 0
            for seed in range(60):
                case = gen.generate(seed, tier=tier)
                top = case.design.modules[-1]
                latches = {pm.actual for it in top.items
                           if isinstance(it, svir.SInst)
                           and it.module == "fz_ulatch"
                           for pm in it.ports if pm.formal == "q"}
                for it in top.items:
                    if isinstance(it, svir.SInst) and it.module in (
                            "fz_lut2p", "fz_lut4p", "fz_lutdp"):
                        if any(pm.formal != "o" and pm.actual in latches
                               for pm in it.ports):
                            hits += 1
                            break
            self.assertGreater(hits, 10,
                               "%s should feed UDP latch outputs to path cells"
                               % tier)

    def test_netlist_constructs(self):
        text = casefile.render(gen.generate(3, tier="S1N"))
        dut, tb = text["dut.sv"], text["tb.sv"]
        self.assertIn("assign #(dq * 0.001) q = q_r;", dut)
        self.assertIn("deassign q_r;", dut)
        self.assertIn("tri0 gsr = fz_gsr.GSR;", dut)
        self.assertIn("fz_gsr fz_gsr();", tb)
        self.assertIn("fz_dff", dut.split("module m0")[1])
        self.assertIn("primitive udp_dff_r", dut)
        self.assertIn("primitive udp_dff_i0", dut)
        self.assertIn("primitive udp_dff_i1", dut)
        self.assertIn("primitive udp_latch", dut)
        self.assertIn("fz_udff_r", dut.split("module m0")[1])
        self.assertIn('always @(posedge clk) begin #0; $display("FZ R %0d act %b"', tb)

    def _top(self, seed, tier):
        case = gen.generate(seed, tier=tier)
        svir.check(case)
        return [m for m in case.design.modules if m.name == "m0"][0]

    def test_m1_shapes(self):
        """Derived clocks, two flip-flops on one, net declaration assigns"""
        mods = {"fz_clkd": 0, "fz_dfx": 0, "fz_dfy": 0, "fz_lcx": 0}
        chained = mixed = 0
        for tier in ("S1N", "S1P", "S1Q"):
            for seed in range(60):
                top = self._top(seed, tier)
                insts = [i for i in top.items if isinstance(i, svir.SInst)]
                clks = {"clk"}
                for i in insts:
                    if i.module in mods:
                        mods[i.module] += 1
                    if i.module == "fz_clkd":
                        pm = {p.formal: p.actual for p in i.ports}
                        if pm["c"] != "clk":
                            chained += 1
                        clks.add(pm["cko"])
                # a cell on a derived clock
                used = [i for i in insts if i.module in ("fz_dfx", "fz_dfy",
                        "fz_dff", "fz_dffs")
                        and any(p.formal == "c" and p.actual in clks - {"clk"}
                                for p in i.ports)]
                self.assertTrue(used, (tier, seed))
                # one design with positive and negative polarity flops
                neg = any(i.module == "fz_dfy"
                          and ("other", 1) in [(l.name, l.value)
                                                for l in i.params]
                          or i.module == "fz_dff"
                          and ("is_c_inv", 1) in [(l.name, l.value)
                                                   for l in i.params]
                          for i in insts)
                mixed += neg
        for m, n in mods.items():
            self.assertGreater(n, 100, m)
        self.assertGreater(chained, 20)
        self.assertGreater(mixed, 50)

    def test_m1_text(self):
        text = casefile.render(gen.generate(3, tier="S1N"))["dut.sv"]
        self.assertIn("wire polarized_clk = c ^ neg_clk;", text)
        self.assertIn("wire i0_pd = (i0 === 1'bz) ? 1'b0 : i0;", text)
        self.assertIn("wire [7:0] lut_s3 = i3_pd ? init[15:8] : init[7:0];",
                      text)

    def test_m1_not_in_sdf_tiers(self):
        for tier in ("S1D", "S1E", "S1C"):
            for seed in range(10):
                top = self._top(seed, tier)
                for i in top.items:
                    if isinstance(i, svir.SInst):
                        self.assertNotIn(i.module, ("fz_clkd", "fz_dfx",
                                                    "fz_dfy", "fz_lcx"))

    def test_m3_shapes(self):
        """S1P/S1Q: cones and cells for path hosting, gated clocks"""
        want = {"fz_lutu": 0, "fz_luta": 0, "fz_lutal": 0, "fz_udpm": 0,
                "fz_recon": 0, "fz_lutps": 0, "fz_clkand": 0}
        const_in = gated = 0
        for tier in ("S1P", "S1Q"):
            for seed in range(60):
                top = self._top(seed, tier)
                insts = [i for i in top.items if isinstance(i, svir.SInst)]
                for i in insts:
                    if i.module in want:
                        want[i.module] += 1
                        if any(p.actual in ("z0", "o1") for p in i.ports
                               if p.formal != "o"):
                            const_in += 1
                clk = [i for i in insts if i.module == "fz_clkand"]
                outs = {p.actual for i in clk for p in i.ports
                        if p.formal == "go"}
                gated += any(p.actual in outs for i in insts
                             if i.module == "fz_dffgp"
                             for p in i.ports if p.formal == "gc")
        for m, n in want.items():
            self.assertGreater(n, 30, m)
        self.assertGreater(const_in, 20)
        self.assertGreater(gated, 50)

    def test_m3_text_and_tiers(self):
        text = casefile.render(gen.generate(3, tier="S1P"))["dut.sv"]
        self.assertIn("wire u = i2_pd ? init[2] : v;", text)
        self.assertIn("primitive udp_mux2", text)
        self.assertIn("(c => go) = 0.1;", text)
        # not in the SDF tiers, whose cells gen_sdf knows
        for tier in ("S1D", "S1E", "S1C", "S1N"):
            t = casefile.render(gen.generate(3, tier=tier))["dut.sv"]
            self.assertNotIn("module fz_lutu", t)


if __name__ == "__main__":
    unittest.main()
