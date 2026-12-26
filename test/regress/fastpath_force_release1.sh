#!/bin/sh
set -xe

# Regression test for interior signal force/release inside svcore & svsim
# regions (both combinational wire and sequential register), verified
# bit-exact across --rtl-islands=off, --sv-engine=fast, --sv-engine=core
# (T=1 and T=4), and --wave.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SV_ENGINE NVC_SIM_THREADS

cat > force_rel.sv <<'EOF'
module leaf_rtl (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] r_acc;
  wire  [7:0] w_mid = r_acc ^ din;

  always @(posedge clk) begin
    if (rst) r_acc <= 8'h10;
    else     r_acc <= w_mid + 8'h03;
  end

  assign dout = w_mid + 8'h01;
endmodule

module force_rel_tb;
  logic       clk = 1'b0;
  logic       rst = 1'b1;
  logic [7:0] din = 8'h05;
  wire  [7:0] dout;

  leaf_rtl u_leaf (.clk(clk), .rst(rst), .din(din), .dout(dout));

  always #5 clk = ~clk;

  initial begin
    #12 rst = 1'b0;
    @(negedge clk); din = 8'h07;
    @(negedge clk); $display("S0 dout=%02h acc=%02h mid=%02h", dout, u_leaf.r_acc, u_leaf.w_mid);

    force u_leaf.w_mid = 8'haa;
    #1;
    $display("S1_FORCE_W dout=%02h mid=%02h", dout, u_leaf.w_mid);
    @(negedge clk);
    $display("S2_AFTER_CLK dout=%02h acc=%02h", dout, u_leaf.r_acc);
    release u_leaf.w_mid;
    #1;
    $display("S3_REL_W dout=%02h mid=%02h", dout, u_leaf.w_mid);

    force u_leaf.r_acc = 8'h55;
    #1;
    $display("S4_FORCE_R dout=%02h acc=%02h", dout, u_leaf.r_acc);
    @(negedge clk);
    $display("S5_HELD_R dout=%02h acc=%02h", dout, u_leaf.r_acc);
    release u_leaf.r_acc;
    @(negedge clk);
    $display("S6_REL_R dout=%02h acc=%02h", dout, u_leaf.r_acc);

    $finish;
  end
endmodule
EOF

for cfg in off fast core; do
  mkdir -p d_$cfg
  (cd d_$cfg
   nvc -a ../force_rel.sv
   if [ "$cfg" = "off" ]; then
     nvc -e --rtl-islands=off force_rel_tb
   else
     nvc -e --sv-engine=$cfg force_rel_tb
   fi
  )
done

(cd d_off  && nvc -r force_rel_tb > ../out_off.txt)
(cd d_fast && nvc -r force_rel_tb > ../out_fast.txt)
(cd d_core && nvc -r --threads=1 force_rel_tb > ../out_core1.txt)
(cd d_core && NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 nvc -r --threads=4 force_rel_tb > ../out_core4.txt)
(cd d_core && nvc -r --threads=4 --wave=../fr.fst --format=fst force_rel_tb > ../out_wave.txt)

diff -u out_off.txt out_fast.txt
diff -u out_off.txt out_core1.txt
diff -u out_off.txt out_core4.txt
diff -u out_off.txt out_wave.txt
test -s fr.fst
grep -q 'S1_FORCE_W dout=ab mid=aa' out_off.txt
