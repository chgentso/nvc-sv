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


"""The real late-observer probes in by-name mode (test/vpi/vpi_probe.c,
test/vhpi/vhpi_probe.c).  Needs a build with lib/vpi_test.so and
lib/vhpi_test.so: set HDLFUZZ_TEST_BUILD=<build dir>, else the tests skip."""

import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from hdlfuzz import access, casefile, caseio, gen, run

BUILD = os.environ.get("HDLFUZZ_TEST_BUILD")


@unittest.skipUnless(BUILD, "HDLFUZZ_TEST_BUILD not set")
class TestProbeByName(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.tools = run.Tools(run.Build(BUILD),
                               cache_root=os.path.join(self.tmp.name, "c"),
                               timeout=60)
        caps = run.probe_build(self.tools.build)
        if not caps.get("probe"):
            self.skipTest("build lacks the probe plug-ins")

    def case(self, tier, seed):
        d = os.path.join(self.tmp.name, "case")
        casefile.write_case(gen.generate(seed, tier), d)
        return caseio.load_case(d)

    def go(self, case, names, **env):
        old = {k: os.environ.get(k) for k in env}
        os.environ.update(env)
        try:
            return run.run_case(self.tools, case, names,
                                os.path.join(self.tmp.name, "w"))
        finally:
            for k, v in old.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v

    def test_sv_by_name_equals_discovered_handles(self):
        case = self.case("S1R", 1)
        res = self.go(case, ["pref", "paref"])
        lines = {k: access.parse_probe(r.text) for k, r in res.items()}
        self.assertGreater(len(lines["pref"]), 100)
        self.assertEqual(lines["pref"], lines["paref"])
        self.assertEqual(access.hidden_names(lines["paref"]), set())

    def test_sv_script_names_by_name(self):
        case = self.case("S1R", 1)
        name = "fz_tb." + case.meta["outputs"][0]
        res = self.go(case, ["paref", "pref"],
                      NVC_PROBE_SCRIPT="30:get:fz_tb.dut.nosuch;"
                      "40:get:" + name + ";50:cb:" + name)
        text = res["paref"].text
        self.assertIn("nosig fz_tb.dut.nosuch", text)
        self.assertRegex(text, r"P 40 get %s [01xz]+" % name)
        self.assertRegex(text, r"P 50 cbreg %s ok" % name)
        # without by-name the same script resolves from the discovered list
        self.assertIn("nosig fz_tb.dut.nosuch", res["pref"].text)

    def test_vhdl_by_name_equals_discovered_handles(self):
        case = self.case("V1", 1)
        res = self.go(case, ["pref", "paref"])
        self.assertEqual(access.parse_probe(res["pref"].text),
                         access.parse_probe(res["paref"].text))
        self.assertGreater(len(access.parse_probe(res["paref"].text)), 50)


if __name__ == "__main__":
    unittest.main()
