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


if __name__ == "__main__":
    unittest.main()
