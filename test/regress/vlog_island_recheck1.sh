set -xe

# A fused always @(...) block that reads bits its event expressions do not
# select (always @(a[1]) y = a[0]) runs only on an event on an expression
# also after its first run: a change of a[0] alone does not wake it
# (IEEE 1800-2017 9.4.2).  Output must be the same as NVC_RTL_ISLANDS=off.

cat >recheck1.sv <<'EOF2'
module recheck1_dut (input logic clk, output logic y, output logic [3:0] z,
                     output logic [3:0] w);
  logic [1:0] a = 0;
  logic [3:0] c = 0;
  always @(a[1]) y = a[0];
  always @(a[1] or c[3:2]) z = {a[0], c[2:0]};
  always @(c[1] or a) w = {c[0], c[3:2], a[0]};   // Reads c[0]
  always @(posedge clk) begin
    a <= a + 2'd1;
    c <= c + 4'd1;
  end
endmodule

module recheck1;
  logic clk = 0;
  wire y;
  wire [3:0] z, w;
  recheck1_dut d (.*);
  always #5 clk = ~clk;
  initial begin
    repeat (12) #10 $display("%0t y=%b z=%b w=%b", $time, y, z, w);
    $finish;
  end
endmodule
EOF2

nodebug() {
  grep -v -e '^\*\* Debug:' || true
}

NVC_RTL_ISLANDS=off nvc --work=woff -a recheck1.sv -e recheck1 -r 2>&1 \
  | nodebug > off.txt
nvc --work=won -a recheck1.sv -e recheck1 -r 2>&1 | nodebug > def.txt
NVC_ISLAND_FAST=0 nvc --work=won -r recheck1 2>&1 | nodebug > nofast.txt
grep -q '^30 y=0 z=0010 w=1001' off.txt
diff -u off.txt def.txt
diff -u off.txt nofast.txt
