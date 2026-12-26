set -xe

nvc --std=2008 -a $TESTDIR/regress/mixed_extcase1.sv \
    $TESTDIR/regress/mixed_extcase1.vhd \
    -e mixed_extcase1 -r 2>&1 | tee out
grep -q "MIXED_EXTCASE_PASSED" out
if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
