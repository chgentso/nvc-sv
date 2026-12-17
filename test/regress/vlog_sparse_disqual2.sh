set -e

nvc -a $TESTDIR/regress/vlog_sparse_disqual2.sv

# Virtual interface forward-declared in a package referenced by qualified name
NVC_SPARSE_VERBOSE=1 NVC_SPARSE_THRESHOLD=1 \
  nvc -e vlog_sparse_disqual2_vif -r vlog_sparse_disqual2_vif > vif.log 2>&1
cat vif.log
grep -q "arr.*dense (optional) -- accessed through a virtual interface" vif.log
grep -q "^PASSED$" vif.log

# Covergroup and class constructor ref arguments bound to array elements
NVC_SPARSE_VERBOSE=1 NVC_SPARSE_THRESHOLD=1 \
  nvc -e vlog_sparse_disqual2_ref -r vlog_sparse_disqual2_ref > ref.log 2>&1
cat ref.log
grep -q "ea.*dense (optional) -- element passed to output/inout/ref" ref.log
grep -q "eb.*dense (optional) -- element passed to output/inout/ref" ref.log
grep -q "^PASSED$" ref.log
