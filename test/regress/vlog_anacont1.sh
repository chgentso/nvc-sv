set -x

# Only the error of the first unit is reported, not a cascade of errors
# about the package analysed after it

nvc-sv -a $TESTDIR/regress/vlog_anacont1.sv > out 2>&1
test $? -ne 0 || exit 1
cat out
grep -q "has no field 'nofield'" out || exit 1
! grep -q "no package named" out || exit 1
test "$(grep -c 'Error:' out)" = 1 || exit 1
