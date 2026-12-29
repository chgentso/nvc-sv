#!/bin/sh
# Negative/error/hang regression tests for VHDL-2019 'value, record aggregates,
# mode views, and front-end error paths (R25-4, 5, 8, 19, 22, 23, 24;
# N5 BUG-1, BUG-2, GAP-1).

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

# Analyze runtime-failure cases together to avoid redundant process startups.
cat > run_cases.vhd <<'EOF'
-- R25-4: empty / whitespace bit_vector'value assigned to non-empty target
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

-- R25-5: malformed real'value and overflowing integer'value fail cleanly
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

-- R25-8: scalar bounds checks in variable and signal record aggregates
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

-- N5 GAP-1: record'value const-bounds array length mismatch & scalar range check
entity n5_recval_arr is end entity;
architecture a of n5_recval_arr is
  type rec is record
    a : bit_vector(3 downto 0);
  end record;
begin
  process
    variable r : rec;
  begin
    r := rec'value("(101010)");
    wait;
  end process;
end architecture;

entity n5_recval_scalar is end entity;
architecture a of n5_recval_scalar is
  type rec is record
    a : natural;
    b : integer;
  end record;
begin
  process
    variable r : rec;
  begin
    r := rec'value("(-1, 0)");
    wait;
  end process;
end architecture;
EOF

nvc --std=2019 -a run_cases.vhd

expect_run_fail r25_4a "does not match"
expect_run_fail r25_4b "does not match"
expect_run_fail r25_5a "Failure:.*mantissa"
expect_run_fail r25_5b "Failure:.*exponent"
expect_run_fail r25_5c "Failure:.*out of range"
expect_run_fail r25_5d "Failure:.*out of range"
expect_run_fail r25_5e "Failure:.*out of range"
expect_run_fail r25_5f "Failure:.*out of range"
expect_run_fail r25_8a "outside of NATURAL range"
expect_run_fail r25_8b "outside of NATURAL range"
expect_run_fail n5_recval_arr "does not match"
expect_run_fail n5_recval_scalar "outside of NATURAL range"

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

# N5 BUG-1: mode-view error paths in sem_check_param_decl, sem_check_port_decl,
# sem_check_view_decl, sem_check_compatible_view, and sem_check_port_map
expect_analyze_fail n5_mv_param "does not denote a mode view" <<'EOF'
entity n5_mv_param is end entity;
architecture a of n5_mv_param is
  type rec is record a : integer; end record;
  procedure p(signal q : view work of rec) is begin end procedure;
begin
end architecture;
EOF

expect_analyze_fail n5_mv_port "does not denote a mode view" <<'EOF'
entity n5_mv_port is
  port ( q : view work of integer );
end entity;
EOF

expect_analyze_fail n5_mv_vdecl "does not denote a mode view" <<'EOF'
package n5_mv_vdecl_p is
  type inner is record x : integer; end record;
  type outer is record sub : inner; end record;
  view v of outer is
    sub : view work;
  end view;
end package;
EOF

expect_analyze_fail n5_mv_compat "Error:" <<'EOF'
package n5_mv_compat_p is
  type rec is record a : integer; end record;
  view v of rec is a : out; end view;
end package;
use work.n5_mv_compat_p.all;
entity n5_mv_compat is
  port ( s : view v );
end entity;
architecture a of n5_mv_compat is
  procedure p1(signal q : view (v) of integer) is begin end procedure;
  procedure p2(signal q : view work of rec) is begin end procedure;
begin
  process begin
    p1(s);
    p2(s);
    wait;
  end process;
end architecture;
EOF

expect_analyze_fail n5_mv_unconn "missing actual for port" <<'EOF'
entity n5_mv_unconn is end entity;
architecture a of n5_mv_unconn is
  component sub is
    port ( q : view work );
  end component;
begin
  u : sub;
end architecture;
EOF

expect_analyze_fail n5_mv_call_unconn "missing actual for formal parameter" <<'EOF'
entity n5_mv_call_unconn is end entity;
architecture a of n5_mv_call_unconn is
  procedure p(signal q : view work) is begin end procedure;
begin
  process begin
    p;
    wait;
  end process;
end architecture;
EOF

# N5 BUG-2: find_element_mode_indication with invalid record field in view decl
expect_analyze_fail n5_mv_badfld "cannot assign to element A" <<'EOF'
entity n5_mv_badfld is end entity;
architecture a of n5_mv_badfld is
  type rec is record a : integer; end record;
  view v of rec is
    bad : in;
    a   : in;
  end view;
  procedure p(signal q : view v) is
  begin
    q.a <= 1;
  end procedure;
begin
end architecture;
EOF
