set -xe

# Regression tests for R33-5 and R33-6:
# Valid UTF-8 JSON output from --scan, --scan --symbols, --fsm, and
# --messages=json for Latin-1 VHDL identifiers and non-UTF-8 / UTF-8 filenames.

python3 - <<'PYEOF'
import json
import os
import subprocess
import sys

def run(args):
    return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

# 1. R33-5: Latin-1 VHDL identifiers in --scan and --scan --symbols
with open("latin1_pkg.vhd", "wb") as f:
    f.write(b"package caf\xe9_pkg is\n  constant caf\xe9_c : integer := 1;\nend package;\n")

for extra in ([], ["--symbols"]):
    p = run(["nvc", "--scan"] + extra + ["latin1_pkg.vhd"])
    assert p.returncode == 0, (extra, p.returncode, p.stderr)
    text = p.stdout.decode("utf-8", "strict")
    obj = json.loads(text)
    assert "WORK.CAF\u00c9_PKG" in obj["units"][0]["name"], obj

# 2. Valid UTF-8 filename must not be double-encoded by --scan or --messages=json
utf8_ok = "caf\u00e9_ok.sv"
with open(utf8_ok, "wb") as f:
    f.write(b"module ok; endmodule\n")

p = run(["nvc", "--scan", utf8_ok])
assert p.returncode == 0, p.stderr
obj = json.loads(p.stdout.decode("utf-8", "strict"))
assert obj["file"] == utf8_ok, obj

utf8_name = "caf\u00e9_err.sv"
with open(utf8_name, "wb") as f:
    f.write(b"module ok; initial begin int x = ; end endmodule\n")

p = run(["nvc", "--messages=json", "-a", utf8_name])
assert p.returncode != 0
lines = [l for l in p.stderr.decode("utf-8", "strict").splitlines() if l.strip()]
assert len(lines) >= 1
found_file = False
for l in lines:
    d = json.loads(l)
    if d.get("file") == utf8_name:
        found_file = True
assert found_file, lines

# 3. R33-5 & R33-6: non-UTF-8 filename (0xFF byte) in --scan and --messages=json
bad_ok = os.fsdecode(b"bad\xffok.sv")
with open(os.fsencode(bad_ok), "wb") as f:
    f.write(b"module bad_ok; endmodule\n")

p = run(["nvc", "--scan", bad_ok])
assert p.returncode == 0, p.stderr
obj = json.loads(p.stdout.decode("utf-8", "strict"))
assert obj["file"] == "bad\u00ffok.sv", obj

bad_bytes = os.fsdecode(b"bad\xffname.sv")
with open(os.fsencode(bad_bytes), "wb") as f:
    f.write(b"module bad; initial begin int x = ; end endmodule\n")

p = run(["nvc", "--messages=json", "-a", bad_bytes])
assert p.returncode != 0
lines = [l for l in p.stderr.decode("utf-8", "strict").splitlines() if l.strip()]
assert len(lines) >= 1
found_bad = False
for l in lines:
    d = json.loads(l)
    if d.get("file") == "bad\u00ffname.sv":
        found_bad = True
assert found_bad, lines

# 4. R33-5: --scan --fsm with Latin-1 VHDL state machine
with open("latin1_fsm.vhd", "wb") as f:
    f.write(
        b"library ieee; use ieee.std_logic_1164.all;\n"
        b"entity caf\xe9_fsm is\n"
        b"  port (clk : in std_logic; o : out std_logic);\n"
        b"end entity;\n"
        b"architecture rtl of caf\xe9_fsm is\n"
        b"  type st_t is (id\xe9e, fin);\n"
        b"  signal st : st_t := id\xe9e;\n"
        b"begin\n"
        b"  process(clk) begin\n"
        b"    if rising_edge(clk) then\n"
        b"      case st is\n"
        b"        when id\xe9e => st <= fin; o <= '0';\n"
        b"        when fin  => st <= id\xe9e; o <= '1';\n"
        b"      end case;\n"
        b"    end if;\n"
        b"  end process;\n"
        b"end architecture;\n"
    )

p = run(["nvc", "--scan", "--fsm", "latin1_fsm.vhd"])
assert p.returncode == 0, p.stderr
obj = json.loads(p.stdout.decode("utf-8", "strict"))
assert obj["language"] == "vhdl", obj

print("PASSED")
PYEOF
