#!/bin/sh
# Negative/error/hang regression tests for VHDL-2019 stdlib, textio, and
# to_string (R25-1, 13, 26; N5 GAP-3).

set -xe

expect_run_fail() {
  name="$1"
  pat="$2"
  rc=0
  nvc --std=2019 -e "$name" -r "$name" > "${name}.out" 2>&1 || rc=$?
  test "$rc" -ne 0
  test "$rc" -lt 128
  ! grep -q "Caught signal" "${name}.out"
  ! grep -q "out of memory" "${name}.out"
  ! grep -q "did not return a value" "${name}.out"
  grep -qiE "$pat" "${name}.out"
}

# R25-1A: analysis-time constant folding of huge precision must not SIGSEGV
cat > r25_1a.vhd <<'EOF'
use std.textio.all;
entity r25_1a is end entity;
architecture a of r25_1a is
  constant c : string := to_string(1.5, 2147483647);
begin
  process begin report c; wait; end process;
end architecture;
EOF
nvc --std=2019 -a r25_1a.vhd
rc=0
nvc --std=2019 -e r25_1a > r25_1a.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
! grep -q "Caught signal" r25_1a.out
grep -qi "invalid DIGITS" r25_1a.out

# Analyze runtime-failure cases together (exercises constant-folding error paths
# under LSan while avoiding redundant process startups).
cat > run_cases.vhd <<'EOF'
-- R25-1B: runtime huge precision (INT_MAX) must fail cleanly, no garbage
use std.textio.all;
entity r25_1b is end entity;
architecture a of r25_1b is
begin
  process
    variable n : natural := 2147483647;
  begin
    report to_string(1.5, n);
    wait;
  end process;
end architecture;

-- R25-1C: runtime precision > INT_MAX must not truncate to int32
use std.textio.all;
entity r25_1c is end entity;
architecture a of r25_1c is
begin
  process
    variable n : natural := 2147483648;
  begin
    report to_string(1.5, n);
    wait;
  end process;
end architecture;

-- R25-26 & R25-13: write(time) with zero, negative, or non-standard unit
use std.textio.all;
entity r25_26a is end entity;
architecture a of r25_26a is
begin
  process
    variable l : line;
  begin
    write(l, 5 ns, unit => 0 ns);
    wait;
  end process;
end architecture;

use std.textio.all;
entity r25_26b is end entity;
architecture a of r25_26b is
begin
  process
    variable l : line;
  begin
    write(l, 5 ns, unit => -1 ns);
    wait;
  end process;
end architecture;

use std.textio.all;
entity r25_13 is end entity;
architecture a of r25_13 is
begin
  process
    variable l : line;
  begin
    write(l, 5 ns, unit => 2 ns);
    wait;
  end process;
end architecture;

-- N5 GAP-3: strict format grammar & bounds in to_string(real, format)
entity n5_fmt_prec is end entity;
architecture a of n5_fmt_prec is
begin
  process begin
    report to_string(1.5, "%.2000000f");
    wait;
  end process;
end architecture;

entity n5_fmt_width is end entity;
architecture a of n5_fmt_width is
begin
  process begin
    report to_string(1.5, "%2000000f");
    wait;
  end process;
end architecture;

entity n5_fmt_bare is end entity;
architecture a of n5_fmt_bare is
begin
  process begin
    report to_string(1.5, "%");
    wait;
  end process;
end architecture;

entity n5_fmt_nospec is end entity;
architecture a of n5_fmt_nospec is
begin
  process begin
    report to_string(1.5, "%10");
    wait;
  end process;
end architecture;

entity n5_fmt_twodot is end entity;
architecture a of n5_fmt_twodot is
begin
  process begin
    report to_string(1.5, "%10.20.30f");
    wait;
  end process;
end architecture;

entity n5_fmt_multi is end entity;
architecture a of n5_fmt_multi is
begin
  process begin
    report to_string(1.5, "%f%f");
    wait;
  end process;
end architecture;

entity n5_fmt_nul is end entity;
architecture a of n5_fmt_nul is
begin
  process begin
    report to_string(1.5, "%f" & nul);
    wait;
  end process;
end architecture;
EOF

nvc --std=2019 -a run_cases.vhd

expect_run_fail r25_1b "invalid DIGITS"
expect_run_fail r25_1c "invalid DIGITS"
expect_run_fail r25_26a "Failure:.*invalid unit"
expect_run_fail r25_26b "Failure:.*invalid unit"
expect_run_fail r25_13 "Failure:.*invalid unit"
expect_run_fail n5_fmt_prec "invalid format"
expect_run_fail n5_fmt_width "invalid format"
expect_run_fail n5_fmt_bare "invalid format"
expect_run_fail n5_fmt_nospec "invalid format"
expect_run_fail n5_fmt_twodot "illegal character"
expect_run_fail n5_fmt_multi "invalid format"
expect_run_fail n5_fmt_nul "invalid format"
