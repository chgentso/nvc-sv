set -x

# IEEE 1800-2017 6.5 / 10.3.2: multiple continuous assignments to a variable
# are rejected in strict mode, and downgraded to a warning under --relaxed.

cat > multi_var.sv <<'EOF'
module multi_var;
  logic a = 1'b0;
  logic sel;
  assign sel = a;
  assign sel = 1'b0;
  initial begin
    #1;
    if (sel !== 1'b0)
      $fatal(1, "expected sel=0, got %b", sel);
    $display("PASSED");
    $finish;
  end
endmodule
EOF

# Strict mode must reject
if nvc -a multi_var.sv 2>strict.log; then
  echo "ERROR: strict mode unexpectedly accepted multi-assign to variable"
  exit 1
fi
grep -q "cannot be driven by more than one continuous assignment" strict.log

# Relaxed mode warns and runs
nvc -a --relaxed multi_var.sv 2>relaxed.log
grep -q "is driven by more than one continuous assignment" relaxed.log
nvc -e multi_var -r multi_var | grep -q "PASSED"
