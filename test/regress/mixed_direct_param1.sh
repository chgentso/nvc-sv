set -xe

nvc --std=2008 -a $TESTDIR/regress/mixed_direct_param1.sv \
    $TESTDIR/regress/mixed_direct_param1.vhd \
    -e mixed_direct_param1 -r 2>&1 | tee out
grep -q "MIXED_DIRECT_PARAM_PASSED" out
if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
