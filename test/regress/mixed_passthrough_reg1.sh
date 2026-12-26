set -xe

nvc --std=2008 -a --relaxed $TESTDIR/regress/mixed_passthrough_reg1.v \
    $TESTDIR/regress/mixed_passthrough_reg1.vhd
nvc --std=2008 -e mixed_passthrough_reg1 -r 2>&1 | tee out
grep -q "MIXED_PASSTHROUGH_REG_PASSED" out
if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
