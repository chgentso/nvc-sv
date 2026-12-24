set -x

# IEEE 1800-2017 10.4.2 / 6.21: automatic variables and foreach iterators
# cannot be referenced in non-blocking intra-assignment event controls, while
# intra-assignment delays and repeat counts may reference them.

cat > ok_nba_delay.sv <<'EOF'
module ok_nba_delay;
  int dst = 0;
  initial begin
    automatic int d = 2;
    dst <= #d 7;
    #5;
    if (dst !== 7) $fatal(1, "expected 7, got %0d", dst);
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_nba_delay.sv
nvc -e ok_nba_delay
nvc -r ok_nba_delay

cat > bad_nba_auto.sv <<'EOF'
module bad_nba_auto;
  int dst;
  initial begin
    automatic int k;
    dst <= @(k) 1;
  end
endmodule
EOF
if nvc -a bad_nba_auto.sv > bad1.out 2>&1; then
  echo "FAIL: automatic var in NBA event control unexpectedly accepted"
  exit 1
fi
grep -q "cannot be referenced in a non-blocking intra-assignment event control" bad1.out

cat > bad_nba_foreach.sv <<'EOF'
module bad_nba_foreach;
  localparam int a[2] = '{1, 2};
  int dst;
  initial begin
    foreach (a[idx])
      dst <= @(idx) 1;
  end
endmodule
EOF
if nvc -a bad_nba_foreach.sv > bad2.out 2>&1; then
  echo "FAIL: foreach iterator in NBA event control unexpectedly accepted"
  exit 1
fi
grep -q "cannot be referenced in a non-blocking intra-assignment event control" bad2.out
