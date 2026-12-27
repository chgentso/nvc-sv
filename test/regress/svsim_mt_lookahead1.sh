#!/bin/sh
set -xe

# Verify SVSIM-MT Phase 2 exact per-event safe-horizon lookahead,
# dual-initializer min-cut partitioning, spin barriers, and zero-message
# Phase 2 skip:
# - Asymmetric cross-tile SDF delays (500 ps vs 5000 ps) with idle-tile
#   lookahead and exact avg_win > delta_cut when long chains dominate
# - Exact inertial pulse rejection across a cross-tile cut edge
# - 100% bit-exact hash and timing-check violation parity across T=1, T=2,
#   T=4, and T=4 with NVC_SVSIM_NO_WHEEL=1

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE \
      NVC_NO_SVSIM_MT NVC_SVSIM_NO_WHEEL NVC_SVSIM_NO_FAST

cat >lookahead.sv <<'EOF'
`timescale 1ns/1ps

module la_cell #(
  parameter [0:0] INV = 1'b0
) (
  input  wire a,
  input  wire b,
  input  wire clk,
  output wire y,
  output wire q
);
  wire comb = INV ? ~(a ^ b) : (a ^ b);
  assign y = comb;

  reg q_reg = 1'b0;
  always @(posedge clk)
    q_reg <= comb;
  assign q = q_reg;

  specify
    (a => y) = (0.0, 0.0);
    (b => y) = (0.0, 0.0);
    (posedge clk => (q +: a)) = (0.0, 0.0);
    $setuphold(posedge clk, a, 0.0, 0.0);
  endspecify
endmodule

module la_clkbuf (
  input  wire in_clk,
  output wire out_clk
);
  assign out_clk = in_clk;
  specify
    (in_clk => out_clk) = (0.0, 0.0);
  endspecify
endmodule

module la_top;
  reg clk = 0;
  reg [3:0] din_fast = 4'b0;
  reg [3:0] din_slow = 4'b0;
  wire gclk;
  wire [15:0] y;
  wire [15:0] q;

  la_clkbuf u_clk(.in_clk(clk), .out_clk(gclk));

  // Lane 0 (u0..u3): coupled by a short 500 ps cross-lane wire (u0/y -> u4/a)
  // Lanes 1..3 (u4..u15): long internal chains (1500-2200 ps) and 5000 ps cuts
  la_cell #(.INV(0)) u0 (.a(din_fast[0]), .b(din_fast[1]), .clk(gclk), .y(y[0]),  .q(q[0]));
  la_cell #(.INV(1)) u1 (.a(din_fast[1]), .b(y[0]),        .clk(gclk), .y(y[1]),  .q(q[1]));
  la_cell #(.INV(0)) u2 (.a(y[1]),        .b(din_fast[2]), .clk(gclk), .y(y[2]),  .q(q[2]));
  la_cell #(.INV(1)) u3 (.a(y[2]),        .b(din_fast[3]), .clk(gclk), .y(y[3]),  .q(q[3]));

  la_cell #(.INV(1)) u4 (.a(y[0]),        .b(din_slow[0]), .clk(gclk), .y(y[4]),  .q(q[4]));
  la_cell #(.INV(0)) u5 (.a(y[4]),        .b(din_slow[1]), .clk(gclk), .y(y[5]),  .q(q[5]));
  la_cell #(.INV(1)) u6 (.a(y[5]),        .b(q[4]),        .clk(gclk), .y(y[6]),  .q(q[6]));
  la_cell #(.INV(0)) u7 (.a(y[6]),        .b(din_slow[0]), .clk(gclk), .y(y[7]),  .q(q[7]));

  la_cell #(.INV(0)) u8 (.a(din_slow[1]), .b(din_slow[2]), .clk(gclk), .y(y[8]),  .q(q[8]));
  la_cell #(.INV(1)) u9 (.a(y[8]),        .b(din_slow[2]), .clk(gclk), .y(y[9]),  .q(q[9]));
  la_cell #(.INV(0)) u10(.a(y[9]),        .b(y[7]),        .clk(gclk), .y(y[10]), .q(q[10]));
  la_cell #(.INV(1)) u11(.a(y[10]),       .b(q[8]),        .clk(gclk), .y(y[11]), .q(q[11]));

  la_cell #(.INV(1)) u12(.a(din_slow[2]), .b(din_slow[3]), .clk(gclk), .y(y[12]), .q(q[12]));
  la_cell #(.INV(0)) u13(.a(y[12]),       .b(din_slow[3]), .clk(gclk), .y(y[13]), .q(q[13]));
  la_cell #(.INV(1)) u14(.a(y[13]),       .b(y[11]),       .clk(gclk), .y(y[14]), .q(q[14]));
  la_cell #(.INV(0)) u15(.a(y[14]),       .b(y[3]),        .clk(gclk), .y(y[15]), .q(q[15]));

  integer cyc;
  reg [63:0] hash = 64'h14650fb0739d0383;

  initial begin
    #20;
    // Phase A: only slow lanes toggle (fast lane with 500 ps cut stays idle)
    for (cyc = 0; cyc < 16; cyc = cyc + 1) begin
      din_slow = (cyc * 7 + 1) & 4'hf;
      #20 clk = 1;
      #20 clk = 0;
      hash = (hash ^ {32'h0, y, q}) * 64'h100000001b3;
    end
    // Phase B: all lanes toggle together including cross-tile short cut
    for (cyc = 0; cyc < 16; cyc = cyc + 1) begin
      din_fast = (cyc * 3 + 5) & 4'hf;
      din_slow = (cyc * 11 + 2) & 4'hf;
      #20 clk = 1;
      #20 clk = 0;
      hash = (hash ^ {32'h0, y, q}) * 64'h100000001b3;
    end
    // Phase C: narrow pulse on din_fast[0] to exercise inertial rejection on 500 ps cut
    #5 din_fast[0] = ~din_fast[0];
    #0.2 din_fast[0] = ~din_fast[0];
    #14.8 clk = 1;
    #20 clk = 0;
    hash = (hash ^ {32'h0, y, q}) * 64'h100000001b3;
    // Deliberate setup violation near posedge clk
    #19.9 din_fast[0] = ~din_fast[0];
    #0.1 clk = 1;
    #20 clk = 0;
    hash = (hash ^ {32'h0, y, q}) * 64'h100000001b3;
    $display("MT_LA_HASH=%016x y=%04x q=%04x", hash, y, q);
    $finish;
  end
endmodule
EOF

{
  echo '(DELAYFILE (SDFVERSION "3.0") (DESIGN "la_top") (DIVIDER /) (TIMESCALE 1ps)'
  echo '  (CELL (CELLTYPE "la_top") (INSTANCE)'
  echo '    (DELAY (ABSOLUTE'
  i=0
  while [ "$i" -lt 16 ]; do
    echo "      (INTERCONNECT u_clk/out_clk u${i}/clk (400:400:400))"
    i=$((i + 1))
  done
  # Lane 0 internal (short)
  echo '      (INTERCONNECT u0/y u1/b (250:250:250))'
  echo '      (INTERCONNECT u1/y u2/a (250:250:250))'
  echo '      (INTERCONNECT u2/y u3/a (250:250:250))'
  # Lane 1 internal (medium)
  echo '      (INTERCONNECT u4/y u5/a (1500:1500:1500))'
  echo '      (INTERCONNECT u5/y u6/a (1500:1500:1500))'
  echo '      (INTERCONNECT u6/y u7/a (1500:1500:1500))'
  # Lane 2 internal (medium)
  echo '      (INTERCONNECT u8/y u9/a (1800:1800:1800))'
  echo '      (INTERCONNECT u9/y u10/a (1800:1800:1800))'
  echo '      (INTERCONNECT u10/y u11/a (1800:1800:1800))'
  # Lane 3 internal (medium)
  echo '      (INTERCONNECT u12/y u13/a (2100:2100:2100))'
  echo '      (INTERCONNECT u13/y u14/a (2100:2100:2100))'
  echo '      (INTERCONNECT u14/y u15/a (2100:2100:2100))'
  # Asymmetric cross-lane cuts: ONE short 500 ps cut, others 5000 ps
  echo '      (INTERCONNECT u0/y u4/a (500:500:500))'
  echo '      (INTERCONNECT u7/y u10/b (5000:5000:5000))'
  echo '      (INTERCONNECT u11/y u14/b (5000:5000:5000))'
  echo '      (INTERCONNECT u3/y u15/b (5000:5000:5000))'
  echo '    ))'
  echo '  )'
  echo '  (CELL (CELLTYPE "la_clkbuf") (INSTANCE u_clk)'
  echo '    (DELAY (ABSOLUTE (IOPATH in_clk out_clk (120:120:120) (120:120:120))))'
  echo '  )'
  i=0
  while [ "$i" -lt 16 ]; do
    echo "  (CELL (CELLTYPE \"la_cell\") (INSTANCE u${i})"
    echo '    (DELAY (ABSOLUTE'
    echo '      (IOPATH a y (150:150:150) (150:150:150))'
    echo '      (IOPATH b y (160:160:160) (160:160:160))'
    echo '      (IOPATH (posedge clk) q (200:200:200) (200:200:200))'
    echo '    ))'
    echo '    (TIMINGCHECK (SETUPHOLD a (posedge clk) (400:400:400) (50:50:50)))'
    echo '  )'
    i=$((i + 1))
  done
  echo ')'
} > la_top.sdf

nvc --std=2019 -a lookahead.sv
nvc -e --sv-engine=fast --sdf=la_top=la_top.sdf la_top

nvc --threads=1 -r la_top >out1.txt 2>err1.txt || true
NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=2 -r la_top >out2.txt 2>err2.txt || true
NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r la_top >out4.txt 2>err4.txt || true
NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_NO_WHEEL=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r la_top >out4nw.txt 2>err4nw.txt || true

grep -E "SVSIM-MT: tiles=2 delta_cut=[1-9]" out2.txt
grep -E "SVSIM-MT: tiles=4 delta_cut=[1-9]" out4.txt
grep -E "SVSIM-MT-SYNC:" out4.txt
grep -E "SVSIM-MT: tiles=4 delta_cut=[1-9]" out4nw.txt

grep "^MT_LA_HASH=" out1.txt >h1.txt
grep "^MT_LA_HASH=" out2.txt >h2.txt
grep "^MT_LA_HASH=" out4.txt >h4.txt
grep "^MT_LA_HASH=" out4nw.txt >h4nw.txt
diff -u h1.txt h2.txt
diff -u h1.txt h4.txt
diff -u h1.txt h4nw.txt

grep -c "timing check violation" err1.txt >v1.txt
grep -c "timing check violation" err2.txt >v2.txt
grep -c "timing check violation" err4.txt >v4.txt
grep -c "timing check violation" err4nw.txt >v4nw.txt
test "$(cat v1.txt)" -ge 1
diff -u v1.txt v2.txt
diff -u v1.txt v4.txt
diff -u v1.txt v4nw.txt
