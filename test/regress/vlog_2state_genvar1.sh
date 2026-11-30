set -xe

# Under --2state=all, a genvar is lowered as MIR_TYPE_VEC2; initialising it
# with vlog_lower_x() avoids setting b-bits on a two-value vector (which
# triggers a MIR assertion in debug builds).

cat >genvar2s.sv <<'EOF2'
module genvar2s;
  logic [3:0] a;
  for (genvar i = 0; i < 4; i++) begin : g
    assign a[i] = i[0];
  end
  initial begin
    #1;
    if (a !== 4'b1010) $fatal(1, "a=%b", a);
    $display("PASSED");
  end
endmodule
EOF2

nvc --work=w2  -a genvar2s.sv -e --2state=all genvar2s -r genvar2s >o2.txt 2>&1
grep -q 'PASSED' o2.txt

nvc --work=w2o -a genvar2s.sv -e --2state=all --rtl-islands=off genvar2s -r genvar2s >o2o.txt 2>&1
grep -q 'PASSED' o2o.txt
