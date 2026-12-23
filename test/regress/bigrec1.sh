set -xe

nvc --std=2019 -a $TESTDIR/regress/bigrec1.vhd

! nvc --std=2019 -e bigrec1 2>err
cat err
grep -q "signal WIDE has 2147483648 sub-elements which is greater than the maximum supported 2147483647" err
