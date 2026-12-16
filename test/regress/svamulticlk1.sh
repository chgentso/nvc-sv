set -x

# An assertion with a second clock is a located "sorry" error, reported once,
# and a non-zero exit status: the assertion must not silently be unchecked.

if nvc -a $TESTDIR/regress/svamulticlk1.sv -e svamulticlk1 -r > out.raw 2>&1; then
   echo "expected a failure"
   exit 1
fi

test "$(grep -c 'sorry, assertions with multiple clocks' out.raw)" = 1
grep -q 'svamulticlk1.sv:5' out.raw
