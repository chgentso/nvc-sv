set -xe

nvc --std=2008 -a $TESTDIR/regress/mixed_kwports1.sv \
    $TESTDIR/regress/mixed_kwports1.vhd \
    -e mixed_kwports1 -r 2>&1 | tee out
grep -q "MIXED_KWPORTS_PASSED" out
if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
