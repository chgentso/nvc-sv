set -xe

pwd
which nvc

nvc -a $TESTDIR/regress/formallive1.sv --emit-formal-rtlil=formallive1.il formallive1
grep -q '^module \\formallive1_formal' formallive1.il
# 10 liveness assertions -> 10 $live cells
test "$(grep -c '^  cell \$live ' formallive1.il)" = 10
# a_fg (general Buchi) + m_fair (liveness assume) -> 2 $fair cells
test "$(grep -c '^  cell \$fair ' formallive1.il)" = 2
grep -q 'sva_0_live' formallive1.il
grep -q 'sva_9_buchi_fair' formallive1.il
grep -q 'sva_10_fair' formallive1.il
