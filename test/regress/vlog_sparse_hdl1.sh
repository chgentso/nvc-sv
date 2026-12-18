set -e

nvc -a $TESTDIR/regress/vlog_sparse_hdl1.sv
nvc -e vlog_sparse_hdl1
nvc -r --stats vlog_sparse_hdl1 > run.log 2>&1
cat run.log

grep -q "^PASSED$" run.log
# 2 sparse arrays, only 2 touched pages (unwritten uvm_hdl_read allocates 0 pages)
grep -q "sparse:2/2p/" run.log

# Force/release on sparse array returns 0 with clean sorry diagnostic
nvc -e vlog_sparse_hdl1_force
! nvc -r vlog_sparse_hdl1_force > force.log 2>&1
cat force.log
grep -q "sorry, force on sparse array .* is not supported" force.log
grep -q "sorry, release on sparse array .* is not supported" force.log
grep -q "force_ok=0 release_ok=0 relread_ok=0" force.log
