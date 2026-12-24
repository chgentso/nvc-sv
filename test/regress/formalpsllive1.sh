set -xe

pwd
which nvc

nvc --std=08 -a $TESTDIR/regress/formalpsllive1.vhd --emit-formal-rtlil=formalpsllive1.il formalpsllive1
grep -q '^module \\formalpsllive1_formal' formalpsllive1.il
# 2 fairness directives (weak rose + Streett strong fairness) -> 2 $fair cells
test "$(grep -c '^  cell \$fair ' formalpsllive1.il)" = 2
# 2 strong assertions (eventually! + until!) -> 2 $live cells
test "$(grep -c '^  cell \$live ' formalpsllive1.il)" = 2
# Streett strong fairness + repeating strong assertions emit $anyseq
grep -q '^  cell \$anyseq ' formalpsllive1.il
grep -q 'psl_0_fair' formalpsllive1.il
grep -q 'psl_1_fair' formalpsllive1.il
grep -q 'psl_2_live' formalpsllive1.il
grep -q 'psl_3_live' formalpsllive1.il

# Verify unclocked strong fairness gives a clean sorry
cat > unclk_fair.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity unclk_fair is
  port (a, b : in std_logic);
end entity;
architecture rtl of unclk_fair is
begin
  strong fairness (a = '1'), (b = '1');
end architecture;
EOF
if nvc --std=08 -a --no-save unclk_fair.vhd --emit-formal-rtlil=unclk.il unclk_fair 2>unclk.err; then
  echo "expected unclocked PSL strong fairness to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*clock' unclk.err
