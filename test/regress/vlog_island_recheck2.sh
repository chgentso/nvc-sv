set -xe

# A fused always @(...) block that reads bits its event expressions do not
# select keeps comparing the values of its expressions after its first run
# (vlog_island_recheck1).  Two non-blocking assignments of a time step that
# change and restore a bit it waits on (r <= 3'b010; r <= 3'b000) are still an
# event (IEEE 1800-2017 9.4.2), after which the block reads the new value of
# the other input.  Output must be the same as NVC_RTL_ISLANDS=off, also
# with --sv-engine=fast.

cat >recheck2.sv <<'EOF2'
module recheck2_dut (input logic clk, output logic [2:0] y,
                     output logic [3:0] z);
  logic [2:0] r = 0;
  always @(r[1]) y = r;                     // Reads r[2] and r[0]
  always @(r[1] or r[0]) z = {r, r[2]};
  always @(posedge clk) begin
    r <= {~r[2], 1'b1, r[2]};
    r <= {~r[2], 1'b0, r[2]};
  end
endmodule

module recheck2;
  logic clk = 0;
  wire [2:0] y;
  wire [3:0] z;
  recheck2_dut d (.*);
  always #5 clk = ~clk;
  initial begin
    repeat (6) #10 $display("%0t y=%b z=%b", $time, y, z);
    $finish;
  end
endmodule
EOF2

nodebug() {
  grep -v -e '^\*\* Debug:' || true
}

NVC_RTL_ISLANDS=off nvc --work=woff -a recheck2.sv -e recheck2 -r 2>&1 \
  | nodebug > off.txt
nvc --work=won -a recheck2.sv -e recheck2 -r 2>&1 | nodebug > def.txt
NVC_ISLAND_FAST=0 nvc --work=won -r recheck2 2>&1 | nodebug > nofast.txt
NVC_SVSIM_STRICT=1 NVC_RTL_ISLANDS=hier nvc --work=wfast -a recheck2.sv -e --sv-engine=fast \
  recheck2 -r 2>&1 | nodebug > fast.txt
cat off.txt
grep -q '^20 y=001 z=0010' off.txt
diff -u off.txt def.txt
diff -u off.txt nofast.txt
diff -u off.txt fast.txt
