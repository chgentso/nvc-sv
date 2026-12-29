set -xe

# Regression tests for R3-1-04 and R3-1-08:
# Reject VHDL real/physical types and literals and unconstrained/zero-width
# ports cleanly during formal RTLIL / SV emission.

python3 - <<'PYEOF'
import subprocess

def run(args):
    return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

# 1. R3-1-04: real port with PSL comparison must not lower as 1-bit
with open("realpsl.vhd", "w") as f:
    f.write(
        "library ieee;\n"
        "use ieee.std_logic_1164.all;\n"
        "entity realpsl is\n"
        "  port (clk : in std_logic; r : in real);\n"
        "end entity;\n"
        "architecture rtl of realpsl is\n"
        "begin\n"
        "  -- psl default clock is rising_edge(clk);\n"
        "  -- psl a0: assert always (r = 1.5);\n"
        "end architecture;\n"
    )
p = run(["nvc", "--std=08", "-a", "--psl", "realpsl.vhd",
         "--emit-formal-rtlil=realpsl.il", "realpsl"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower() and "real" in p.stderr.lower(), p.stderr

# 2. R3-1-04: physical/time port rejected cleanly
with open("physpsl.vhd", "w") as f:
    f.write(
        "library ieee;\n"
        "use ieee.std_logic_1164.all;\n"
        "entity physpsl is\n"
        "  port (clk : in std_logic; t : in time);\n"
        "end entity;\n"
        "architecture rtl of physpsl is\n"
        "begin\n"
        "  -- psl default clock is rising_edge(clk);\n"
        "  -- psl a0: assert always (t = 1 ns);\n"
        "end architecture;\n"
    )
p = run(["nvc", "--std=08", "-a", "--psl", "physpsl.vhd",
         "--emit-formal-rtlil=physpsl.il", "physpsl"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

# 3. R3-1-04: array of real rejected cleanly
with open("realarr.vhd", "w") as f:
    f.write(
        "library ieee;\n"
        "use ieee.std_logic_1164.all;\n"
        "entity realarr is\n"
        "  port (clk : in std_logic);\n"
        "end entity;\n"
        "architecture rtl of realarr is\n"
        "  type rarr_t is array (0 to 3) of real;\n"
        "  signal ra : rarr_t := (others => 0.0);\n"
        "begin\n"
        "  -- psl default clock is rising_edge(clk);\n"
        "  -- psl a0: assert always (ra(0) = 1.5);\n"
        "end architecture;\n"
    )
p = run(["nvc", "--std=08", "-a", "--psl", "realarr.vhd",
         "--emit-formal-rtlil=realarr.il", "realarr"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower() and "real" in p.stderr.lower(), p.stderr

# 4. R3-1-08: unconstrained std_logic_vector port rejected cleanly
with open("z5.vhd", "w") as f:
    f.write(
        "library ieee;\n"
        "use ieee.std_logic_1164.all;\n"
        "entity z5 is\n"
        "  port (a : in std_logic_vector; y : out std_logic);\n"
        "end entity;\n"
        "architecture rtl of z5 is\n"
        "begin\n"
        "  y <= '0';\n"
        "end architecture;\n"
    )
p = run(["nvc", "--std=08", "-a", "--no-save", "z5.vhd",
         "--emit-formal-rtlil=z5.il", "z5"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

# 5. R3-1-08: null-range port rejected cleanly
with open("znull.vhd", "w") as f:
    f.write(
        "library ieee;\n"
        "use ieee.std_logic_1164.all;\n"
        "entity znull is\n"
        "  port (a : in std_logic_vector(0 to -1); y : out std_logic);\n"
        "end entity;\n"
        "architecture rtl of znull is\n"
        "begin\n"
        "  y <= '0';\n"
        "end architecture;\n"
    )
p = run(["nvc", "--std=08", "-a", "--no-save", "znull.vhd",
         "--emit-formal-rtlil=znull.il", "znull"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

# 6. R3-1-08: unconstrained port rejected cleanly in --emit-formal-sv wrapper
with open("z5psl.vhd", "w") as f:
    f.write(
        "library ieee;\n"
        "use ieee.std_logic_1164.all;\n"
        "entity z5psl is\n"
        "  port (clk : in std_logic; a : in std_logic_vector; y : out std_logic);\n"
        "end entity;\n"
        "architecture rtl of z5psl is\n"
        "begin\n"
        "  -- psl default clock is rising_edge(clk);\n"
        "  -- psl a0: assert always (y = '0');\n"
        "end architecture;\n"
    )
p = run(["nvc", "--std=08", "-a", "--psl", "z5psl.vhd",
         "--emit-formal-sv=z5psl_wrap.sv", "z5psl"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

print("PASSED")
PYEOF
