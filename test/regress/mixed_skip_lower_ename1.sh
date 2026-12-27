set -xe

nvc --std=2008 -a $TESTDIR/regress/mixed_skip_lower_ename1.sv \
    $TESTDIR/regress/mixed_skip_lower_ename1.vhd \
    -e mixed_skip_lower_ename1 -r 2>&1 | tee out
grep -q "MIXED_SKIP_LOWER_ENAME_PASSED" out
if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
