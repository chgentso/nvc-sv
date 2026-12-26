#!/bin/sh
set -xe

# Stress test for SVSIM-MT (YAWNS) post-route simulation:
# - Integrated clock gating (ICG latch + AND) with SDF delays
# - Asymmetric rise/fall IOPATH delays + INTERCONNECT delays
# - Inertial pulse rejection (narrow glitch cancelled vs wide pulse propagated)
# - Multi-fanout + cross-lane feedback + SETUPHOLD timing checks with notifier
# - Bit-exact parity across --rtl-islands=off, T=1, T=2, T=4 (forced MT), and --wave

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE NVC_NO_SVSIM_MT

cat >cells.sv <<'EOF'
`timescale 1ns/1ps

module icg_cell (
  input  wire clk_in,
  input  wire en,
  output wire clk_out
);
  reg en_lat = 1'b0;
  always @(clk_in or en) begin
    if (!clk_in)
      en_lat <= en;
  end
  assign clk_out = clk_in & en_lat;
  specify
    (clk_in => clk_out) = (0.0, 0.0);
  endspecify
endmodule

module delay_cell #(
  parameter [0:0] INV = 1'b0
) (
  input  wire a,
  input  wire b,
  input  wire clk,
  output wire y,
  output wire q,
  output wire ntf_out
);
  wire comb = INV ? ~(a ^ b) : (a ^ b);
  assign y = comb;

  reg q_reg = 1'b0;
  reg ntf = 1'b0;
  always @(posedge clk)
    q_reg <= comb;
  assign q = q_reg;
  assign ntf_out = ntf;

  specify
    (a => y) = (0.0, 0.0);
    (b => y) = (0.0, 0.0);
    (posedge clk => (q +: a)) = (0.0, 0.0);
    $setuphold(posedge clk, a, 0.0, 0.0, ntf);
  endspecify
endmodule

module svsim_mt_stress1;
  reg clk = 0;
  reg en_a = 1;
  reg en_b = 1;
  reg [3:0] din = 4'b0;
  wire gclk_a, gclk_b;
  wire [15:0] y, q, ntf;

  icg_cell u_icg_a (.clk_in(clk), .en(en_a), .clk_out(gclk_a));
  icg_cell u_icg_b (.clk_in(clk), .en(en_b), .clk_out(gclk_b));

  // 4 stages x 4 lanes; stages 0,2 on gclk_a, stages 1,3 on gclk_b
  delay_cell #(.INV(0)) u0  (.a(din[0]), .b(din[1]), .clk(gclk_a), .y(y[0]),  .q(q[0]),  .ntf_out(ntf[0]));
  delay_cell #(.INV(1)) u1  (.a(din[1]), .b(din[2]), .clk(gclk_a), .y(y[1]),  .q(q[1]),  .ntf_out(ntf[1]));
  delay_cell #(.INV(0)) u2  (.a(din[2]), .b(din[3]), .clk(gclk_a), .y(y[2]),  .q(q[2]),  .ntf_out(ntf[2]));
  delay_cell #(.INV(1)) u3  (.a(din[3]), .b(din[0]), .clk(gclk_a), .y(y[3]),  .q(q[3]),  .ntf_out(ntf[3]));

  delay_cell #(.INV(1)) u4  (.a(y[0]),   .b(y[1]),   .clk(gclk_b), .y(y[4]),  .q(q[4]),  .ntf_out(ntf[4]));
  delay_cell #(.INV(0)) u5  (.a(y[1]),   .b(y[2]),   .clk(gclk_b), .y(y[5]),  .q(q[5]),  .ntf_out(ntf[5]));
  delay_cell #(.INV(1)) u6  (.a(y[2]),   .b(y[3]),   .clk(gclk_b), .y(y[6]),  .q(q[6]),  .ntf_out(ntf[6]));
  delay_cell #(.INV(0)) u7  (.a(y[3]),   .b(y[0]),   .clk(gclk_b), .y(y[7]),  .q(q[7]),  .ntf_out(ntf[7]));

  delay_cell #(.INV(0)) u8  (.a(y[4]),   .b(q[0]),   .clk(gclk_a), .y(y[8]),  .q(q[8]),  .ntf_out(ntf[8]));
  delay_cell #(.INV(1)) u9  (.a(y[5]),   .b(q[1]),   .clk(gclk_a), .y(y[9]),  .q(q[9]),  .ntf_out(ntf[9]));
  delay_cell #(.INV(0)) u10 (.a(y[6]),   .b(q[2]),   .clk(gclk_a), .y(y[10]), .q(q[10]), .ntf_out(ntf[10]));
  delay_cell #(.INV(1)) u11 (.a(y[7]),   .b(q[3]),   .clk(gclk_a), .y(y[11]), .q(q[11]), .ntf_out(ntf[11]));

  delay_cell #(.INV(1)) u12 (.a(y[8]),   .b(q[4]),   .clk(gclk_b), .y(y[12]), .q(q[12]), .ntf_out(ntf[12]));
  delay_cell #(.INV(0)) u13 (.a(y[9]),   .b(q[5]),   .clk(gclk_b), .y(y[13]), .q(q[13]), .ntf_out(ntf[13]));
  delay_cell #(.INV(1)) u14 (.a(y[10]),  .b(q[6]),   .clk(gclk_b), .y(y[14]), .q(q[14]), .ntf_out(ntf[14]));
  delay_cell #(.INV(0)) u15 (.a(y[11]),  .b(q[7]),   .clk(gclk_b), .y(y[15]), .q(q[15]), .ntf_out(ntf[15]));

  integer cyc;
  reg [63:0] hash = 64'h14650fb0739d0383;

  initial begin
    #10;
    for (cyc = 0; cyc < 24; cyc = cyc + 1) begin
      en_a = (cyc % 4 != 2);
      en_b = (cyc % 3 != 1);
      din = (cyc * 7 + 1) & 4'hf;
      if (cyc == 8) begin
        // Narrow 40ps glitch on din[0] (shorter than u0 IOPATH 150ps -> inertial cancel)
        #2 din[0] = ~din[0];
        #0.04 din[0] = ~din[0];
        #7.96 clk = 1;
      end else begin
        #10 clk = 1;
      end
      #10 clk = 0;
      hash = (hash ^ {16'h0, ntf, y, q}) * 64'h100000001b3;
    end
    // Deliberate setup violation on u0/a near posedge clk
    en_a = 1'b1;
    #9.90 din = 4'b1010;
    #0.10 clk = 1;
    #10 clk = 0;
    hash = (hash ^ {16'h0, ntf, y, q}) * 64'h100000001b3;
    $display("SVSIM_MT_STRESS_HASH=%016x y=%04x q=%04x ntf=%04x", hash, y, q, ntf);
    $finish;
  end
endmodule
EOF

{
  echo '(DELAYFILE (SDFVERSION "3.0") (DESIGN "svsim_mt_stress1") (DIVIDER /) (TIMESCALE 1ps)'
  echo '  (CELL (CELLTYPE "svsim_mt_stress1") (INSTANCE)'
  echo '    (DELAY (ABSOLUTE'
  for i in 0 1 2 3 8 9 10 11; do
    echo "      (INTERCONNECT u_icg_a/clk_out u${i}/clk (260:260:260))"
  done
  for i in 4 5 6 7 12 13 14 15; do
    echo "      (INTERCONNECT u_icg_b/clk_out u${i}/clk (280:280:280))"
  done
  echo '      (INTERCONNECT u0/y u4/a (250:250:250))'
  echo '      (INTERCONNECT u1/y u4/b (300:300:300))'
  echo '      (INTERCONNECT u1/y u5/a (260:260:260))'
  echo '      (INTERCONNECT u2/y u5/b (310:310:310))'
  echo '      (INTERCONNECT u2/y u6/a (270:270:270))'
  echo '      (INTERCONNECT u3/y u6/b (320:320:320))'
  echo '      (INTERCONNECT u3/y u7/a (280:280:280))'
  echo '      (INTERCONNECT u0/y u7/b (330:330:330))'
  echo '      (INTERCONNECT u4/y u8/a (250:250:250))'
  echo '      (INTERCONNECT u0/q u8/b (340:340:340))'
  echo '      (INTERCONNECT u5/y u9/a (260:260:260))'
  echo '      (INTERCONNECT u1/q u9/b (350:350:350))'
  echo '      (INTERCONNECT u6/y u10/a (270:270:270))'
  echo '      (INTERCONNECT u2/q u10/b (360:360:360))'
  echo '      (INTERCONNECT u7/y u11/a (280:280:280))'
  echo '      (INTERCONNECT u3/q u11/b (370:370:370))'
  echo '      (INTERCONNECT u8/y u12/a (250:250:250))'
  echo '      (INTERCONNECT u4/q u12/b (340:340:340))'
  echo '      (INTERCONNECT u9/y u13/a (260:260:260))'
  echo '      (INTERCONNECT u5/q u13/b (350:350:350))'
  echo '      (INTERCONNECT u10/y u14/a (270:270:270))'
  echo '      (INTERCONNECT u6/q u14/b (360:360:360))'
  echo '      (INTERCONNECT u11/y u15/a (280:280:280))'
  echo '      (INTERCONNECT u7/q u15/b (370:370:370))'
  echo '    ))'
  echo '  )'
  echo '  (CELL (CELLTYPE "icg_cell") (INSTANCE u_icg_a)'
  echo '    (DELAY (ABSOLUTE (IOPATH clk_in clk_out (110:110:110) (130:130:130))))'
  echo '  )'
  echo '  (CELL (CELLTYPE "icg_cell") (INSTANCE u_icg_b)'
  echo '    (DELAY (ABSOLUTE (IOPATH clk_in clk_out (120:120:120) (140:140:140))))'
  echo '  )'
  i=0
  while [ "$i" -lt 16 ]; do
    dr=$((150 + (i % 4) * 15))
    df=$((120 + (i % 4) * 10))
    dq=$((180 + (i % 4) * 12))
    echo "  (CELL (CELLTYPE \"delay_cell\") (INSTANCE u${i})"
    echo "    (DELAY (ABSOLUTE"
    echo "      (IOPATH a y (${dr}:${dr}:${dr}) (${df}:${df}:${df}))"
    echo "      (IOPATH b y (${df}:${df}:${df}) (${dr}:${dr}:${dr}))"
    echo "      (IOPATH (posedge clk) q (${dq}:${dq}:${dq}) (${dq}:${dq}:${dq}))"
    echo "    ))"
    echo "    (TIMINGCHECK (SETUPHOLD a (posedge clk) (400:400:400) (50:50:50)))"
    echo "  )"
    i=$((i + 1))
  done
  echo ')'
} > stress.sdf

# Kernel reference (--rtl-islands=off)
mkdir -p d_ref d_fast
(cd d_ref
 nvc --std=2019 -a ../cells.sv
 nvc -e --rtl-islands=off --sdf=svsim_mt_stress1=../stress.sdf svsim_mt_stress1
 nvc -r svsim_mt_stress1 >../out_ref.txt 2>../err_ref.txt || true
)

# Fast (svsim) build
(cd d_fast
 nvc --std=2019 -a ../cells.sv
 nvc -e --sv-engine=fast --sdf=svsim_mt_stress1=../stress.sdf svsim_mt_stress1
 nvc --threads=1 -r svsim_mt_stress1 >../out1.txt 2>../err1.txt || true
 NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=2 -r svsim_mt_stress1 >../out2.txt 2>../err2.txt || true
 NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r svsim_mt_stress1 >../out4.txt 2>../err4.txt || true
 NVC_SVSIM_MT_FORCE=1 nvc --threads=4 -r --wave=../wave4.fst --format=fst svsim_mt_stress1 >../outw.txt 2>../errw.txt || true
)

grep -E "SVSIM-MT: tiles=2 delta_cut=[1-9]" out2.txt
grep -E "SVSIM-MT: tiles=4 delta_cut=[1-9]" out4.txt

for tag in ref 1 2 4 w; do
  grep "^SVSIM_MT_STRESS_HASH=" out_${tag}.txt 2>/dev/null || grep "^SVSIM_MT_STRESS_HASH=" out${tag}.txt
done > /dev/null

grep "^SVSIM_MT_STRESS_HASH=" out_ref.txt > h_ref.txt
grep "^SVSIM_MT_STRESS_HASH=" out1.txt    > h_1.txt
grep "^SVSIM_MT_STRESS_HASH=" out2.txt    > h_2.txt
grep "^SVSIM_MT_STRESS_HASH=" out4.txt    > h_4.txt
grep "^SVSIM_MT_STRESS_HASH=" outw.txt    > h_w.txt

diff -u h_ref.txt h_1.txt
diff -u h_ref.txt h_2.txt
diff -u h_ref.txt h_4.txt
diff -u h_ref.txt h_w.txt
test -s wave4.fst

grep -c "timing check violation" err_ref.txt > v_ref.txt
grep -c "timing check violation" err1.txt    > v_1.txt
grep -c "timing check violation" err2.txt    > v_2.txt
grep -c "timing check violation" err4.txt    > v_4.txt
grep -c "timing check violation" errw.txt    > v_w.txt
test "$(cat v_ref.txt)" -ge 1
diff -u v_ref.txt v_1.txt
diff -u v_ref.txt v_2.txt
diff -u v_ref.txt v_4.txt
diff -u v_ref.txt v_w.txt
