set -xe

# A continuous assignment of an island evaluated before time zero gives
# its output an event when the simulation starts if the value has a 0 or
# 1 bit, as the driver of the assignment does without islands, so a
# process waiting for the output runs at time zero.  Reports are compared
# without delta cycle numbers.

cat >initev1.sv <<'EOF2'
module initev1_dut(input logic [3:0] a, input logic [3:0] b,
                   output logic [3:0] xa, output logic [3:0] xb,
                   output logic [3:0] xz);
  assign xa = a ^ 4'hf;
  assign xb = b ^ 4'hf;
  assign xz = 4'bz;                // Still z: not an event
endmodule

module initev1;
  logic clk = 0; logic [3:0] a = 0, b;
  wire [3:0] xa, xb, xz;
  initev1_dut u(.*);
  always @(posedge clk) a <= a + 4'd1;
  always @(xa) $display("%0t xa=%h", $time, xa);
  always @(xb) $display("%0t xb=%h", $time, xb);
  always @(xz) $display("%0t xz=%h", $time, xz);
  initial begin
    #5 clk = 1; b = 4'd5;
    #5 clk = 0; #5 clk = 1; #1 $finish;
  end
endmodule
EOF2

NVC_RTL_ISLANDS=off nvc --work=woff -a initev1.sv -e initev1 -r >off.txt 2>&1
nvc --work=won -a initev1.sv -e initev1 -r >def.txt 2>&1
nvc --work=won -r --no-island-fast initev1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a initev1.sv -e initev1 -r >spec0.txt 2>&1
grep -q '^0 xa=f' off.txt
sed -i '/^\*\* Debug: /d' off.txt def.txt   # debug builds only: JIT code footprint
diff -u off.txt def.txt
sed -i '/^\*\* Debug: /d' off.txt nofast.txt   # debug builds only: JIT code footprint
diff -u off.txt nofast.txt
sed -i '/^\*\* Debug: /d' off.txt spec0.txt   # debug builds only: JIT code footprint
diff -u off.txt spec0.txt
