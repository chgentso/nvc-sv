set -e

nvc -a $TESTDIR/regress/vlog_sparse_disqual1.sv

# Required-band disqualified >2^31-bit arrays emit two-location sorry
! nvc -e vlog_sparse_disqual1_ev 2>&1
! nvc -e vlog_sparse_disqual1_slice 2>&1
! nvc -e vlog_sparse_disqual1_port 2>&1

# $bits on >2^31-bit array emits clean sorry instead of wrapping at 32 bits
cat > bits.sv <<'EOF'
module vlog_sparse_disqual1_bits;
  typedef logic [31:0] big_t [0:(1<<27)-1];
  localparam int N = $bits(big_t);
  initial $display("%0d", N);
endmodule
EOF
! nvc -a bits.sv 2>&1

# Optional-band plan output under NVC_SPARSE_VERBOSE=1
NVC_SPARSE_VERBOSE=1 NVC_SPARSE_THRESHOLD=1 \
  nvc -e vlog_sparse_disqual1_opt -r vlog_sparse_disqual1_opt 2>&1

# --sparse-threshold=0 disables sparse planning completely
NVC_SPARSE_VERBOSE=1 \
  nvc -e --sparse-threshold=0 vlog_sparse_disqual1_opt \
      -r vlog_sparse_disqual1_opt > off.log 2>&1
! grep -q "sparse array" off.log

# NVC_SPARSE_THRESHOLD env wins over --sparse-threshold=0
NVC_SPARSE_VERBOSE=1 NVC_SPARSE_THRESHOLD=1 \
  nvc -e --sparse-threshold=0 vlog_sparse_disqual1_opt \
      -r vlog_sparse_disqual1_opt > envwin.log 2>&1
grep -q "mem_ok.*sparse (optional)" envwin.log
grep -q "mem_ev.*dense (optional)" envwin.log
