set -e

nvc -a $TESTDIR/regress/vlog_sparse2.sv

nvc -e vlog_sparse2
nvc -r --stats vlog_sparse2 > run1.log 2>&1
cat run1.log
grep -q "^PASSED2$" run1.log
grep -q "sparse:2/5p/" run1.log

nvc -e --2state=all vlog_sparse2_4s
nvc -r --stats vlog_sparse2_4s > run2.log 2>&1
cat run2.log
grep -q "^PASSED2_2STATE$" run2.log
grep -q "sparse:1/2p/" run2.log
