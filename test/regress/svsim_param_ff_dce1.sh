#!/bin/sh
set -xe

# Parameter-shared leaf cells with dead register outputs (support-mask DCE):
# - DFF_ENABLE=0 leaves both register cones dead; ASYNC_SR=0/1 selects which
#   register output is live for each parameter-shared body
# - cloned bodies sharing declaration nodes must not report false multi-driver
#   errors and must stay bit-exact against the kernel and RTL islands
# - NVC_SVSIM_NO_LUT_DCE=1 must produce the same output

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_NO_LUT_DCE

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >pff.sv <<'EOF2'
`timescale 1ns/1ps

module pff #(
  parameter [15:0] LUT_INIT    = 16'h0000,
  parameter [0:0]  DFF_ENABLE  = 1'b0,
  parameter [0:0]  ASYNC_SR    = 1'b0,
  parameter [0:0]  SET_NORESET = 1'b0,
  parameter [0:0]  NEG_CLK     = 1'b0
) (
  input  wire I0, I1, I2, I3, CLK, SR,
  output wire O, LO
);
  wire [7:0] s3 = I3 ? LUT_INIT[15:8] : LUT_INIT[7:0];
  wire [3:0] s2 = I2 ? s3[7:4] : s3[3:0];
  wire [1:0] s1 = I1 ? s2[3:2] : s2[1:0];
  wire       lut_o = I0 ? s1[1] : s1[0];

  wire pclk = CLK ^ NEG_CLK;
  reg o_reg = 1'b0;
  always @(posedge pclk)
    o_reg <= lut_o;

  reg o_reg_async = 1'b0;
  always @(posedge pclk, posedge SR)
    if (SR)
      o_reg_async <= SET_NORESET;
    else
      o_reg_async <= lut_o;

  assign O  = DFF_ENABLE ? (ASYNC_SR ? o_reg_async : o_reg) : lut_o;
  assign LO = lut_o;
endmodule

module pff_top;
  reg clk = 1'b0;
  reg sr = 1'b0;
  reg [3:0] din = 4'h0;

  wire [7:0] o, lo;

  // Two instances share the DFF_ENABLE=0 body (both registers dead)
  pff #(.LUT_INIT(16'h6996), .DFF_ENABLE(1'b0)) u0
    (.I0(din[0]), .I1(din[1]), .I2(din[2]), .I3(din[3]), .CLK(clk), .SR(sr), .O(o[0]), .LO(lo[0]));
  pff #(.LUT_INIT(16'hA55A), .DFF_ENABLE(1'b0)) u1
    (.I0(din[1]), .I1(din[2]), .I2(din[3]), .I3(din[0]), .CLK(clk), .SR(sr), .O(o[1]), .LO(lo[1]));

  // Parameter-sharing clones with live synchronous register
  pff #(.LUT_INIT(16'h3CC3), .DFF_ENABLE(1'b1), .ASYNC_SR(1'b0)) u2
    (.I0(din[2]), .I1(din[3]), .I2(din[0]), .I3(din[1]), .CLK(clk), .SR(sr), .O(o[2]), .LO(lo[2]));
  pff #(.LUT_INIT(16'h3CC3), .DFF_ENABLE(1'b1), .ASYNC_SR(1'b0)) u3
    (.I0(din[3]), .I1(din[0]), .I2(din[1]), .I3(din[2]), .CLK(clk), .SR(sr), .O(o[3]), .LO(lo[3]));

  // Async-set/reset register output live, sync register dead
  pff #(.LUT_INIT(16'h9669), .DFF_ENABLE(1'b1), .ASYNC_SR(1'b1), .SET_NORESET(1'b1)) u4
    (.I0(din[0]), .I1(din[2]), .I2(din[1]), .I3(din[3]), .CLK(clk), .SR(sr), .O(o[4]), .LO(lo[4]));
  pff #(.LUT_INIT(16'h9669), .DFF_ENABLE(1'b1), .ASYNC_SR(1'b1), .SET_NORESET(1'b0)) u5
    (.I0(din[1]), .I1(din[3]), .I2(din[2]), .I3(din[0]), .CLK(clk), .SR(sr), .O(o[5]), .LO(lo[5]));

  // Third clone of the live synchronous-register body
  pff #(.LUT_INIT(16'h3CC3), .DFF_ENABLE(1'b1), .ASYNC_SR(1'b0)) u6
    (.I0(din[0]), .I1(din[2]), .I2(din[3]), .I3(din[1]), .CLK(clk), .SR(sr), .O(o[6]), .LO(lo[6]));

  // Mixed shared body: LUT only and live FF share the same LUT_INIT but differ in DFF_ENABLE
  pff #(.LUT_INIT(16'h5AA5), .DFF_ENABLE(1'b0)) u7
    (.I0(din[3]), .I1(din[2]), .I2(din[1]), .I3(din[0]), .CLK(clk), .SR(sr), .O(o[7]), .LO(lo[7]));

  integer cyc;
  reg [63:0] hash = 64'hcbf29ce484222325;

  initial begin
    for (cyc = 0; cyc < 64; cyc = cyc + 1) begin
      din = (cyc * 7 + 5) & 4'hf;
      if (cyc == 20)
        sr = 1'b1;
      if (cyc == 21)
        sr = 1'b0;
      #10 clk = 1'b1;
      #10 clk = 1'b0;
      hash = (hash ^ {32'h0, o, lo}) * 64'h100000001b3;
    end
    $display("PFF_HASH=%016x o=%02x lo=%02x", hash, o, lo);
    $finish;
  end
endmodule
EOF2

nvc --work=w_off --rtl-islands=off -a pff.sv
nvc --work=w_off --rtl-islands=off -e pff_top
nvc --work=w_off --rtl-islands=off -r pff_top 2>&1 | nodebug > off.txt

nvc --work=w_isl --sv-engine=islands -a pff.sv
nvc --work=w_isl --sv-engine=islands -e pff_top
nvc --work=w_isl --sv-engine=islands -r pff_top 2>&1 | nodebug > isl.txt

nvc --work=w_fast --sv-engine=fast -a pff.sv
nvc --work=w_fast --sv-engine=fast -e pff_top
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=w_fast --sv-engine=fast \
    -r pff_top > fast.raw 2> fast.err
grep -v '^SVSIM' fast.raw > fast.txt
cat fast.err >> fast.txt

NVC_SVSIM_NO_LUT_DCE=1 nvc --work=w_fast --sv-engine=fast -r pff_top 2>&1 | nodebug > nodce.txt

grep '^PFF_HASH=' off.txt > h_off.txt
grep '^PFF_HASH=' isl.txt > h_isl.txt
grep '^PFF_HASH=' fast.txt > h_fast.txt
grep '^PFF_HASH=' nodce.txt > h_nodce.txt
diff -u h_off.txt h_isl.txt
diff -u h_off.txt h_fast.txt
diff -u h_off.txt h_nodce.txt
! grep -q 'multi-driver\|OBS_MULTI_DRIVER\|error' fast.txt
# The support-mask pruning must remove at least one dead net/register cone
grep -q '^SVSIM-RT: .* dead=[1-9]' fast.err
grep -q '^SVSIM: W_FAST\.PFF#0 svsim' fast.raw
