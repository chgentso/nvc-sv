set -xe

# Regression tests for R33-8 and R33-9:
# - R33-8: -H / -M reject overflowing size values without wrapping
# - R33-9: --print-deps handles SV and mixed VHDL+SV work libraries cleanly

cat > top.sv <<'SVEOF'
module sv_top(input logic a, output logic b);
  assign b = a;
endmodule
SVEOF

cat > ent.vhd <<'VHDLEOF'
library ieee;
use ieee.std_logic_1164.all;
entity vhdl_ent is
  port (a : in std_logic; b : out std_logic);
end entity;
architecture rtl of vhdl_ent is
begin
  b <= a;
end architecture;
VHDLEOF

# R33-8: overflowing / invalid -H and -M sizes must fail cleanly
for flag in -H -M; do
  for bad in 9007199254740992g 9223372036854775807k 99999999999999999999999 0 -4m 16x abc; do
    rc=0
    nvc "$flag" "$bad" -a top.sv > size.out 2>&1 || rc=$?
    test "$rc" -ne 0
    test "$rc" -lt 128
    grep -qiE "too large|invalid size" size.out
  done
done

# Valid size still works
nvc -H 64m -M 16m --work=w:wl -a top.sv

# R33-9: --print-deps on SV-only work library (explicit unit and no args)
nvc --work=w:wl --print-deps sv_top > deps_sv.out 2>&1
grep -q "top.sv" deps_sv.out

nvc --work=w:wl --print-deps > deps_all_sv.out 2>&1
grep -q "top.sv" deps_all_sv.out

# R33-9: --print-deps on mixed VHDL+SV work library
nvc --work=w:wl -a ent.vhd
nvc --work=w:wl --print-deps > deps_mixed.out 2>&1
grep -q "top.sv" deps_mixed.out
grep -q "ent.vhd" deps_mixed.out

# BUG-5: --print-deps after -e on SV top and SV package import deps
cat > pkg.sv <<'SVEOF'
package sv_pkg;
  parameter int W = 4;
endpackage
SVEOF

cat > top_pkg.sv <<'SVEOF'
module sv_top_pkg;
  import sv_pkg::*;
  logic [W-1:0] x;
endmodule
SVEOF

nvc --work=w:wl -a pkg.sv top_pkg.sv
nvc --work=w:wl -e sv_top
nvc --work=w:wl --print-deps sv_top > deps_sv_elab.out 2>&1
grep -q "SV_TOP.elab" deps_sv_elab.out
grep -q "top.sv" deps_sv_elab.out

nvc --work=w:wl -e sv_top_pkg
nvc --work=w:wl --print-deps sv_top_pkg > deps_sv_pkg.out 2>&1
grep -q "SV_TOP_PKG.elab" deps_sv_pkg.out
grep -q "SV_PKG" deps_sv_pkg.out
grep -q "pkg.sv" deps_sv_pkg.out
grep -q "top_pkg.sv" deps_sv_pkg.out

# R33-9: invalid option reports --print-deps (not make)
rc=0
nvc --work=w:wl --print-deps --no-such-opt > deps_opt.out 2>&1 || rc=$?
test "$rc" -ne 0
grep -q -- "--print-deps" deps_opt.out
