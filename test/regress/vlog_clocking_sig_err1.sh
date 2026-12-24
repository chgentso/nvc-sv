set -x

# Clocking block signals must refer to nets or variables, not subroutines or
# types (IEEE 1800-2017 14.3).

cat > bad_clk_fn.sv <<'EOF'
module bad_clk_fn;
  wire clk;
  function logic helper();
    return 1'b0;
  endfunction
  clocking cb @(posedge clk);
    input helper;
  endclocking
endmodule
EOF
if nvc -a bad_clk_fn.sv > bad.out 2>&1; then
  echo "FAIL: function used as clocking signal unexpectedly accepted"
  exit 1
fi
grep -q "must be a net or variable" bad.out
