set -e

nvc -a $TESTDIR/regress/vlog_sparse1.sv
nvc -e vlog_sparse1
nvc -r --stats vlog_sparse1 > run.log 2>&1
cat run.log

grep -q "^PASSED$" run.log

# Exactly 1 sparse array with 4 touched pages (pages 0, 1, 2, 2^17-1)
grep -q "sparse:1/4p/" run.log

# Check maxrss stays below 150 MB (153600 kB) on release builds
# (debug/ASan builds reserve shadow memory inflating maxrss)
if ! ${NVC:-nvc} --version | grep -q '\[debug\]' && [ -z "${ASAN_OPTIONS:-}" ]; then
  maxrss=$(sed -n 's/.*maxrss:\([0-9][0-9]*\)kB.*/\1/p' run.log | tail -n 1)
  if [ -z "$maxrss" ]; then
    echo "FAIL: maxrss not found in --stats output"
    exit 1
  fi
  if [ "$maxrss" -ge 153600 ]; then
    echo "FAIL: maxrss ${maxrss}kB >= 153600kB"
    exit 1
  fi
fi
