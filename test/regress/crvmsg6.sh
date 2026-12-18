set -xe

# A call that fails again and again lists its constraints a few times only
nvc --std=2019 -a $TESTDIR/regress/crvmsg6.sv -e crvmsg6
nvc -r crvmsg6 > out.txt 2> err.txt
grep -qx PASSED out.txt
test $(grep -c 'conflicting constraint at .*crvmsg6\.sv:3:' err.txt) -eq 6
test $(grep -c 'not listed again' err.txt) -eq 7

# The solver detail stays behind NVC_CRV_DEBUG and includes file:line
! grep -q 'crv:' err.txt
NVC_CRV_DEBUG=1 nvc -r crvmsg6 2> dbg.txt >/dev/null
grep -q 'crv: unsatisfiable core includes the constraint at .*crvmsg6\.sv:3:' dbg.txt
