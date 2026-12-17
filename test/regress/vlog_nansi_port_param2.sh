set -x

# The dimensions of a non-ANSI port that depend on a parameter are compared
# per instance at elaboration: the default N makes them inconsistent here.

nvc -a $TESTDIR/regress/vlog_nansi_port_param2.v

if nvc -e vlog_nansi_port_param2 > out.raw 2>&1; then
   echo "expected an elaboration error"
   exit 1
fi

grep -q "inconsistent dimensions for 'o'" out.raw
