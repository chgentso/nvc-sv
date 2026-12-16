set -x

# A source file given without a command and -r of a unit that was not
# elaborated name what to type.

cp $TESTDIR/regress/plusargs9v.vhd hello.vhd

nvc hello.vhd 2> err1.txt && exit 1
grep -q 'missing command' err1.txt
grep -q 'nvc-sv -a hello.vhd -e <top> -r' err1.txt

nvc -a hello.vhd
nvc -r plusargs9v 2> err2.txt && exit 1
grep -q 'not elaborated' err2.txt
grep -q -e '-e <top>' err2.txt
