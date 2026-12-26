set -e

nvc -a $TESTDIR/regress/vlog_sparse_banked1.sv

# Default 16 Mbit threshold (256 Mbit banked aggregate): 32 x 8 Mbit banks
# promote to sparse (32 sparse arrays, 1 touched page each), while 32 x 256 Kbit
# small_rf stay dense.
nvc -e vlog_sparse_banked1
nvc -r --stats vlog_sparse_banked1 > run_def.log 2>&1
cat run_def.log
grep -q "^PASSED$" run_def.log
grep -q "sparse:32/32p/" run_def.log

# Lower 512 Kbit threshold: 32 x 256 Kbit = 8 Mbit aggregate still stays dense
# because each small_rf instance is below the 512 Kbit per-array floor.
NVC_SPARSE_THRESHOLD=512k nvc -e vlog_sparse_banked1
NVC_SPARSE_THRESHOLD=512k nvc -r --stats vlog_sparse_banked1 > run_4m.log 2>&1
cat run_4m.log
grep -q "^PASSED$" run_4m.log
grep -q "sparse:32/32p/" run_4m.log
