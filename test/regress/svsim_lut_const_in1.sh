#!/bin/sh
set -xe

# P0-2 regression: 7-input combinational cone mixing 5 internal FFs with
# primary input ports (en initialized to 1'b1, sel toggled after t=0) and a
# tie_hi/1'bx cone must not be pre-probed on zeroed arena memory or have live
# FFs deleted by support-mask DCE.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_NO_LUT_DCE

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >lut_const.sv <<'EOF2'
`timescale 1ns/1ps

module dut (
  input  wire clk,
  input  wire d,
  input  wire en,
  input  wire sel,
  input  wire tie_hi,
  input  wire x_in,
  output wire y,
  output wire y2
);
  reg r0 = 1'b0, r1 = 1'b0, r2 = 1'b0, r3 = 1'b0, r4 = 1'b0;
  always @(posedge clk) begin
    r0 <= d;
    r1 <= r0 ^ sel;
    r2 <= r1 ^ d;
    r3 <= r2;
    r4 <= r3 ^ r0;
  end

  // 7 inputs: 5 internal FFs + 2 primary input ports (en, sel)
  assign y  = en ? (sel ? r4 : (r0 ^ r1)) : (r2 ^ r3);
  // 7 inputs including tie_hi (initialized to 1'b1 in TB) and x_in
  assign y2 = tie_hi ? (r0 ^ r2 ^ r4 ^ r1 ^ r3) : x_in;
endmodule

module top;
  reg clk = 1'b0;
  reg d = 1'b0;
  reg en = 1'b1;
  reg sel = 1'b0;
  reg tie_hi = 1'b1;
  reg x_in = 1'bx;
  wire y, y2;

  dut u0 (.clk(clk), .d(d), .en(en), .sel(sel),
          .tie_hi(tie_hi), .x_in(x_in), .y(y), .y2(y2));

  integer i;
  reg [63:0] hash = 64'h84222325cbf29ce4;
  initial begin
    for (i = 0; i < 40; i = i + 1) begin
      d = i[0] ^ i[2];
      if (i == 5)  sel = 1'b1;
      if (i == 12) en  = 1'b0;
      if (i == 18) en  = 1'b1;
      if (i == 24) sel = 1'b0;
      if (i == 30) tie_hi = 1'b0;
      #5 clk = 1'b1;
      #5 clk = 1'b0;
      hash = (hash ^ {60'h0, y === 1'b1, y === 1'b0,
                       y2 === 1'b1, y2 === 1'b0}) * 64'h100000001b3;
    end
    $display("LUT_CONST_HASH=%016x y=%b y2=%b", hash, y, y2);
    $finish;
  end
endmodule
EOF2

nvc --work=w_off --rtl-islands=off -a lut_const.sv
nvc --work=w_off --rtl-islands=off -e top
nvc --work=w_off --rtl-islands=off -r top 2>&1 | nodebug > off.txt

nvc --work=w_fast --sv-engine=fast -a lut_const.sv
nvc --work=w_fast --sv-engine=fast -e top
nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug > fast1.txt
nvc --work=w_fast --sv-engine=fast -r --threads=4 top 2>&1 | nodebug > fast4.txt
NVC_SVSIM_NO_LUT_DCE=1 nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug > nodce.txt

grep '^LUT_CONST_HASH=' off.txt > h_off.txt
grep '^LUT_CONST_HASH=' fast1.txt > h_fast1.txt
grep '^LUT_CONST_HASH=' fast4.txt > h_fast4.txt
grep '^LUT_CONST_HASH=' nodce.txt > h_nodce.txt
diff -u h_off.txt h_fast1.txt
diff -u h_off.txt h_fast4.txt
diff -u h_off.txt h_nodce.txt
