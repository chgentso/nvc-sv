set -xe

nvc --std=2008 -a $TESTDIR/regress/mixed_real_comb1.sv \
    $TESTDIR/regress/mixed_real_comb1.vhd \
    -e --rtl-islands=off mixed_real_comb1 -r 2>&1 | tee out1
grep -q "MIXED_REAL_COMB_PASSED" out1
if grep -qi "fail\|failure\|fatal" out1; then exit 1; fi

nvc --std=2008 -e mixed_real_comb1 -r 2>&1 | tee out2
grep -q "MIXED_REAL_COMB_PASSED" out2
if grep -qi "fail\|failure\|fatal" out2; then exit 1; fi
