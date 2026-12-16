set -xe

! nvc -a $TESTDIR/regress/crashb_extern1.sv 2>err
grep -q "sorry, a method of class 'crashb_c' defined outside of the class" err
