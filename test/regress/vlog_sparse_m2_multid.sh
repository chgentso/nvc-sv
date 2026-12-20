set -e

nvc -a $TESTDIR/regress/vlog_sparse_m2_multid.sv
nvc -e vlog_sparse_m2_multid
nvc -r --stats vlog_sparse_m2_multid > run.log 2>&1
cat run.log

grep -q "^PASSED$" run.log
# 2 sparse arrays, 2 pages in mem2d + 2 pages in bmem3d = 4 pages
grep -q "sparse:2/4p/" run.log

if ! ${NVC:-nvc} --version | grep -q '\[debug\]' && [ -z "${ASAN_OPTIONS:-}" ]; then
  maxrss=$(sed -n 's/.*maxrss:\([0-9][0-9]*\)kB.*/\1/p' run.log | tail -n 1)
  if [ -z "$maxrss" ] || [ "$maxrss" -ge 153600 ]; then
    echo "FAIL: maxrss=${maxrss}kB"
    exit 1
  fi
fi

# Sparse vs dense equivalence on SMALL version
nvc -a -DSMALL $TESTDIR/regress/vlog_sparse_m2_multid.sv
NVC_SPARSE_THRESHOLD=0 nvc -e vlog_sparse_m2_multid -r vlog_sparse_m2_multid 2>&1 \
  | grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' > dense.out
NVC_SPARSE_THRESHOLD=1 nvc -e vlog_sparse_m2_multid -r --stats vlog_sparse_m2_multid > sp_raw.out 2>&1
grep -q "sparse:2/" sp_raw.out
grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' sp_raw.out > sparse.out
diff -u dense.out sparse.out
