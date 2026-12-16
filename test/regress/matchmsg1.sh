set -xe

nvc --std=2008 -a $TESTDIR/regress/matchmsg1.vhd -e matchmsg1 -r 2>err || true
grep -q "STD_LOGIC_1164: '-' operand for matching ordering operator" err
