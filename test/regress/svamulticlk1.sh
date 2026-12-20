set -x

# Multi-clock assertions (IEEE 1800-2017 16.13) now evaluate cleanly.
nvc -a $TESTDIR/regress/svamulticlk1.sv -e svamulticlk1 -r > out.raw 2>&1
grep -q '^PASSED$' out.raw
