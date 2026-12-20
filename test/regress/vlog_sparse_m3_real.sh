set -e

nvc -a $TESTDIR/regress/vlog_sparse_m3_real.sv
nvc -e vlog_sparse_m3_real
nvc -r --stats vlog_sparse_m3_real > run.log 2>&1
cat run.log

grep -q "^PASSED$" run.log
# 3 sparse arrays: u_sub.r (1p), r (3p: 0, 1024, NR-1), sr (2p: 0, NSR-1) = 6p
grep -q "sparse:3/6p/" run.log

if ! ${NVC:-nvc} --version | grep -q '\[debug\]' && [ -z "${ASAN_OPTIONS:-}" ]; then
  maxrss=$(sed -n 's/.*maxrss:\([0-9][0-9]*\)kB.*/\1/p' run.log | tail -n 1)
  if [ -z "$maxrss" ] || [ "$maxrss" -ge 153600 ]; then
    echo "FAIL: maxrss=${maxrss}kB"
    exit 1
  fi
fi

# Sparse vs dense equivalence on SMALL version
nvc -a -DSMALL $TESTDIR/regress/vlog_sparse_m3_real.sv
NVC_SPARSE_THRESHOLD=0 nvc -e vlog_sparse_m3_real -r vlog_sparse_m3_real 2>&1 \
  | grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' > dense.out
NVC_SPARSE_THRESHOLD=1 nvc -e vlog_sparse_m3_real -r --stats vlog_sparse_m3_real > sp_raw.out 2>&1
grep -q "sparse:3/" sp_raw.out
grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' sp_raw.out > sparse.out
diff -u dense.out sparse.out
