set -xe

# Report deltas of SystemVerilog islands must equal --rtl-islands=off.  An
# island output read by a process outside the island, and an island input
# written by a blocking assignment, must not add a delta cycle before the
# non-blocking assignment region: register outputs (inside the island and
# outside) change in the same delta cycle as without islands.

cat >delta1.sv <<'EOF2'
module delta1_dut(input logic clk, input logic [3:0] d, input logic [3:0] b,
                  output logic [3:0] q, output logic clk_cp,
                  output logic [3:0] xb);
  always_ff @(posedge clk) q <= d;
  assign clk_cp = clk;
  assign xb = b ^ 4'hf;
endmodule

module delta1;
  logic clk = 0; logic [3:0] d = 3, b = 0, a = 0;
  wire [3:0] q, xb; wire clk_cp;
  delta1_dut u(.*);
  always @(posedge clk) a <= a + 4'd1;
  always @(q) if ($time > 0) $info("q=%h", q);
  always @(clk_cp) if ($time > 0) $info("clk_cp=%b", clk_cp);
  always @(xb) if ($time > 0) $info("xb=%h", xb);
  always @(a) if ($time > 0) $info("a=%h", a);
  initial begin
    #5 clk = 1; b = 4'd5;
    #5 clk = 0; d = 7;
    #5 clk = 1;
    #5 $finish;
  end
endmodule
EOF2

NVC_RTL_ISLANDS=off nvc --work=woff -a delta1.sv -e delta1 -r >off.txt 2>&1
nvc --work=won -a delta1.sv -e delta1
nvc --work=won -r delta1 >def.txt 2>&1
nvc --work=won -r --no-island-fast delta1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a delta1.sv -e delta1 -r >spec0.txt 2>&1
grep -q '5ns+2: q=3' off.txt
sed -i '/^\*\* Debug: /d' off.txt def.txt   # debug builds only: JIT code footprint
diff -u off.txt def.txt
sed -i '/^\*\* Debug: /d' off.txt nofast.txt   # debug builds only: JIT code footprint
diff -u off.txt nofast.txt
sed -i '/^\*\* Debug: /d' off.txt spec0.txt   # debug builds only: JIT code footprint
diff -u off.txt spec0.txt
