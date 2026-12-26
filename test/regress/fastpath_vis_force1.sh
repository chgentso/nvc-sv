#!/bin/sh
set -xe

# Regression & stress test for visibility invariants on fast paths:
# 1. Interior signal force/release inside svcore & svsim regions
#    (both sequential register and combinational wire).
# 2. Hierarchical bind onto a pure-RTL leaf module reading interior nets.
# Verified bit-exact across --rtl-islands=off, --sv-engine=fast,
# --sv-engine=core (T=1 and T=4), and --wave.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SV_ENGINE NVC_SIM_THREADS

cat > vis_force.sv <<'EOF'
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

module bind_mon (
  input logic       clk,
  input logic [7:0] acc_obs,
  input logic [7:0] mid_obs
);
  always @(posedge clk)
    $display("BIND T=%0t acc=%02h mid=%02h", $time, acc_obs, mid_obs);
endmodule

module vis_force_tb;
  logic       clk = 1'b0;
  logic       rst = 1'b1;
  logic [7:0] din = 8'h05;
  wire  [7:0] dout;

  leaf_rtl u_leaf (.clk(clk), .rst(rst), .din(din), .dout(dout));

  // Bind monitor onto pure-RTL leaf inspecting interior reg and wire
  bind leaf_rtl bind_mon u_mon (.clk(clk), .acc_obs(r_acc), .mid_obs(w_mid));

  always #5 clk = ~clk;

  initial begin
    #12 rst = 1'b0;
    @(negedge clk); din = 8'h07;
    @(negedge clk); $display("S0 dout=%02h acc=%02h mid=%02h", dout, u_leaf.r_acc, u_leaf.w_mid);

    // Force interior combinational wire
    force u_leaf.w_mid = 8'haa;
    #1;
    $display("S1_FORCE_W dout=%02h mid=%02h", dout, u_leaf.w_mid);
    @(negedge clk);
    $display("S2_AFTER_CLK dout=%02h acc=%02h", dout, u_leaf.r_acc);
    release u_leaf.w_mid;
    #1;
    $display("S3_REL_W dout=%02h mid=%02h", dout, u_leaf.w_mid);

    // Force interior sequential register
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
  nvc --work=w_$cfg -a vis_force.sv
  if [ "$cfg" = "off" ]; then
    nvc --work=w_$cfg -e --rtl-islands=off vis_force_tb
  else
    nvc --work=w_$cfg -e --sv-engine=$cfg vis_force_tb
  fi
done

nvc --work=w_off  -r vis_force_tb > out_off.txt
nvc --work=w_fast -r vis_force_tb > out_fast.txt
nvc --work=w_core -r --threads=1 vis_force_tb > out_core1.txt
NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc --work=w_core -r --threads=4 vis_force_tb > out_core4.txt
nvc --work=w_core -r --threads=4 --wave=vis.fst --format=fst vis_force_tb > out_wave.txt

diff -u out_off.txt out_fast.txt
diff -u out_off.txt out_core1.txt
diff -u out_off.txt out_core4.txt
diff -u out_off.txt out_wave.txt
test -s vis.fst

grep -q 'S1_FORCE_W dout=ab mid=aa' out_off.txt
grep -q 'S4_FORCE_R dout=' out_off.txt
grep -q 'BIND T=' out_off.txt
