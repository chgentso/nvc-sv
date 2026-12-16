set -x

# The warning about plusargs and a missing VHPI plugin is only for designs
# that cannot see them: a Verilog design reads them with $value$plusargs.

nvc -a $TESTDIR/regress/plusargs9.sv -e plusargs9 -r +NAME=x > sv.txt 2>&1
grep -q 'got x' sv.txt
! grep -q 'no VHPI plugin' sv.txt

nvc -a $TESTDIR/regress/plusargs9v.vhd -e plusargs9v -r --stop-time=1ns +NAME=x > vhdl.txt 2>&1
grep -q 'no VHPI plugin' vhdl.txt
