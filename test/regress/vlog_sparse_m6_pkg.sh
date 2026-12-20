set -e

nvc -a $TESTDIR/regress/vlog_sparse_m6_pkg.sv
nvc -e vlog_sparse_m6_pkg
nvc -r --stats vlog_sparse_m6_pkg > run.log 2>&1
cat run.log

grep -q "^PASSED$" run.log
# 4 package arrays + 2 $unit arrays = 6 sparse arrays
grep -q "sparse:6/" run.log

if ! ${NVC:-nvc} --version | grep -q '\[debug\]' && [ -z "${ASAN_OPTIONS:-}" ]; then
  maxrss=$(sed -n 's/.*maxrss:\([0-9][0-9]*\)kB.*/\1/p' run.log | tail -n 1)
  if [ -z "$maxrss" ] || [ "$maxrss" -ge 153600 ]; then
    echo "FAIL: maxrss=${maxrss}kB"
    exit 1
  fi
fi

# Rewritten $unit namespace with a hierarchical reference
nvc -a -DUNIT_HREF $TESTDIR/regress/vlog_sparse_m6_pkg.sv
nvc -e vlog_sparse_m6_pkg -r --stats vlog_sparse_m6_pkg > href.log 2>&1
grep -q "^PASSED$" href.log
grep -q "sparse:6/" href.log

# Sparse vs dense equivalence on SMALL version
nvc -a -DSMALL $TESTDIR/regress/vlog_sparse_m6_pkg.sv
NVC_SPARSE_THRESHOLD=0 nvc -e vlog_sparse_m6_pkg -r vlog_sparse_m6_pkg 2>&1 \
  | grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' > dense.out
NVC_SPARSE_THRESHOLD=1 nvc -e vlog_sparse_m6_pkg -r --stats vlog_sparse_m6_pkg > sp_raw.out 2>&1
grep -q "sparse:6/" sp_raw.out
grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' sp_raw.out > sparse.out
diff -u dense.out sparse.out

# Dense overflow guard: disqualified huge package array must emit clean sorry
cat > disqual_pkg.sv <<'EOF'
package bad_pkg;
  logic [31:0] huge [1 << 27];
  task automatic set_elem(output logic [31:0] x);
    x = 32'h1234;
  endtask
endpackage

module disqual_pkg_top;
  initial begin
    bad_pkg::set_elem(bad_pkg::huge[0]);
    $display("%h", bad_pkg::huge[0]);
  end
endmodule
EOF
nvc -a disqual_pkg.sv
if nvc -e disqual_pkg_top -r disqual_pkg_top > disqual.log 2>&1; then
  echo "FAIL: disqualified huge package array unexpectedly succeeded"
  exit 1
fi
cat disqual.log
grep -qi "sorry" disqual.log
grep -q "sparse storage prevented here" disqual.log
! grep -qi "fatal_trace\|array of .* elements is too large" disqual.log

# Dense overflow guard with --sparse-threshold=0 on huge package array
if NVC_SPARSE_THRESHOLD=0 nvc -e disqual_pkg_top -r disqual_pkg_top > disqual0.log 2>&1; then
  echo "FAIL: huge package array with threshold 0 unexpectedly succeeded"
  exit 1
fi
cat disqual0.log
grep -qi "sorry.*too large" disqual0.log
! grep -qi "fatal_trace\|array of .* elements is too large" disqual0.log
