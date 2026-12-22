set -x

nvc -a $TESTDIR/regress/vlog_plusargs_underscore1.sv \
    -e vlog_plusargs_underscore1 \
    -r +d1=_ +d2=___ +b1=__ +o1=_ +h1=___ +e1= +ok1=4_2 > out.txt 2>&1
grep -q '^PASSED$' out.txt
