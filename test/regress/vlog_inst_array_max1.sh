set -x

# Oversized module/checker instance arrays must be rejected cleanly during
# elaboration instead of timing out or exhausting memory.

cat > big_inst_arr.sv <<'EOF'
module leaf;
endmodule

module big_inst_arr;
  leaf u [0:100000000] ();
endmodule
EOF
nvc -a big_inst_arr.sv
if nvc -e big_inst_arr > big.out 2>&1; then
  echo "FAIL: oversized instance array unexpectedly elaborated"
  exit 1
fi
grep -q "more elements than the maximum supported" big.out
