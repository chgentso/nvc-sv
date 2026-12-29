#!/bin/sh
# Negative/error/hang regression tests for VHDL-2019, stdlib, and front-end
# (R25-1, 4, 5, 8, 13, 19, 22, 23, 24, 26).

set -xe

expect_run_fail() {
  name="$1"
  pat="$2"
  cat > "${name}.vhd"
  nvc --std=2019 -a "${name}.vhd" -e "$name"
  rc=0
  nvc --std=2019 -r "$name" > "${name}.out" 2>&1 || rc=$?
  test "$rc" -ne 0
  test "$rc" -lt 128
  ! grep -q "Caught signal" "${name}.out"
  ! grep -q "out of memory" "${name}.out"
  ! grep -q "did not return a value" "${name}.out"
  grep -qiE "$pat" "${name}.out"
}

expect_analyze_fail() {
  name="$1"
  pat="$2"
  cat > "${name}.vhd"
  rc=0
  nvc --std=2019 -a "${name}.vhd" > "${name}.out" 2>&1 || rc=$?
  test "$rc" -ne 0
  test "$rc" -lt 128
  ! grep -q "Caught signal" "${name}.out"
  ! grep -q "unhandled tree kind" "${name}.out"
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

# R25-1B: runtime huge precision (INT_MAX) must fail cleanly, no garbage
expect_run_fail r25_1b "invalid DIGITS" <<'EOF'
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
EOF

# R25-1C: runtime precision > INT_MAX must not truncate to int32
expect_run_fail r25_1c "invalid DIGITS" <<'EOF'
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
EOF

# R25-4: empty / whitespace bit_vector'value assigned to non-empty target
expect_run_fail r25_4a "does not match" <<'EOF'
entity r25_4a is end entity;
architecture a of r25_4a is
begin
  process
    variable v : bit_vector(3 downto 0);
  begin
    v := bit_vector'value("");
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_4b "does not match" <<'EOF'
entity r25_4b is end entity;
architecture a of r25_4b is
begin
  process
    variable v : bit_vector(3 downto 0);
  begin
    v := bit_vector'value("   ");
    wait;
  end process;
end architecture;
EOF

# R25-5: malformed real'value and overflowing integer'value fail cleanly
expect_run_fail r25_5a "Failure:.*mantissa" <<'EOF'
entity r25_5a is end entity;
architecture a of r25_5a is
begin
  process
    variable v : real;
  begin
    v := real'value("");
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_5b "Failure:.*exponent" <<'EOF'
entity r25_5b is end entity;
architecture a of r25_5b is
begin
  process
    variable v : real;
  begin
    v := real'value("1.0e");
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_5c "Failure:.*out of range" <<'EOF'
entity r25_5c is end entity;
architecture a of r25_5c is
begin
  process
    variable v : integer;
  begin
    v := integer'value("999999999999999999999999");
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_5d "Failure:.*out of range" <<'EOF'
entity r25_5d is end entity;
architecture a of r25_5d is
begin
  process
    variable v : integer;
  begin
    v := integer'value("9223372036854775808");
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_5e "Failure:.*out of range" <<'EOF'
entity r25_5e is end entity;
architecture a of r25_5e is
begin
  process
    variable v : integer;
  begin
    v := integer'value("16#ffffffffffffffff#");
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_5f "Failure:.*out of range" <<'EOF'
entity r25_5f is end entity;
architecture a of r25_5f is
begin
  process
    variable v : integer;
  begin
    v := integer'value("1e100");
    wait;
  end process;
end architecture;
EOF

# R25-8: scalar bounds checks in variable and signal record aggregates
expect_run_fail r25_8a "outside of NATURAL range" <<'EOF'
entity r25_8a is end entity;
architecture a of r25_8a is
  type ri is record a : natural; b : integer; end record;
begin
  process
    variable v : ri;
    variable x : integer := -1;
  begin
    v := (a => x, b => 0);
    wait;
  end process;
end architecture;
EOF

expect_run_fail r25_8b "outside of NATURAL range" <<'EOF'
entity r25_8b is end entity;
architecture a of r25_8b is
  type ri is record a : natural; b : integer; end record;
  signal s : ri;
begin
  process
    variable x : integer := -1;
  begin
    s <= (a => x, b => 0);
    wait for 1 ns;
    wait;
  end process;
end architecture;
EOF

# R25-19: parser NULL-type guard on malformed mode view indication
expect_analyze_fail r25_19 "does not denote a mode view" <<'EOF'
entity r25_19 is
  port ( q : view work );
end entity;
EOF

# R25-22: cyclic generic map must not hang in _type_eq
expect_analyze_fail r25_22 "Error:" <<'EOF'
package r25_22_gp is
  generic (type t is private;
  function id(x : t) return t;
 package;
package body r25_22_gp is
  function id(x : t) return t is begin return x; end function;
end package body;
EOF

# R25-23A/B: invalid view indication must not SIGSEGV or fatal_trace
expect_analyze_fail r25_23a "no visible declaration" <<'EOF'
package r25_23a_p is
  type rec is record a : integer; end record;
  type arr is array (natural range <>) of rec;
  view v of rec is a : out; end view;
end package;
use work.r25_23a_p.all;
entity r25_23a is end;
architecture a of r25_23a is
  procedure proc2(signal q : view (notdecl) of arr(0 to 1)) is
  begin
    q(1).a <= 22;
  end procedure;
begin
end;
EOF

expect_analyze_fail r25_23b "not allowed in an expression" <<'EOF'
package r25_23b_p is
  type rec is record a : integer; end record;
  type arr is array (natural range <>) of rec;
  view v of rec is a : out; end view;
end package;
use work.r25_23b_p.all;
entity r25_23b is end;
architecture a of r25_23b is
  procedure proc1(signal q : view v) is begin end procedure;
  procedure proc2(signal q : view (proc1) of arr(0 to 1)) is
  begin
    q(1).a <= 22;
  end procedure;
begin
end;
EOF

# R25-24: architecture of missing entity instantiating itself must not SIGSEGV
expect_analyze_fail r25_24 "not found" <<'EOF'
architecture r25_24_a of r25_24_missing_entity is
begin
  u : entity r25_24_a;
end;
EOF

# R25-26 & R25-13: write(time) with zero, negative, or non-standard unit
expect_run_fail r25_26a "Failure:.*invalid unit" <<'EOF'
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
EOF

expect_run_fail r25_26b "Failure:.*invalid unit" <<'EOF'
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
EOF

expect_run_fail r25_13 "Failure:.*invalid unit" <<'EOF'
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
EOF
