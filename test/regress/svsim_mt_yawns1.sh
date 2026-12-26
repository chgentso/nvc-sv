#!/bin/sh
set -xe

# Verify Phase 2b SVSIM-MT (YAWNS conservative positive-delay multi-core
# windowing) for post-route SDF netlists:
# - svsim stays enabled under --threads=2 and --threads=4
# - YAWNS partitioner produces positive Delta_cut across INTERCONNECT/IOPATH
#   stages and executes multi-tile epochs
# - 100% bit-exact output and timing-check violation parity across
#   --threads=1, --threads=2, and --threads=4

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE NVC_NO_SVSIM_MT

cat >cells.sv <<'EOF'
`timescale 1ns/1ps

module mt_cell #(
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

module mt_clkbuf (
  input  wire in_clk,
  output wire out_clk
);
  assign out_clk = in_clk;
  specify
    (in_clk => out_clk) = (0.0, 0.0);
  endspecify
endmodule

module mt_top;
  reg clk = 0;
  reg [3:0] din = 4'b0;
  wire gclk;
  wire [15:0] y;
  wire [15:0] q;

  mt_clkbuf u_clk(.in_clk(clk), .out_clk(gclk));

  // 4 lanes x 4 stages with cross-lane dependencies
  mt_cell #(.INV(0)) u0 (.a(din[0]), .b(din[1]), .clk(gclk), .y(y[0]),  .q(q[0]));
  mt_cell #(.INV(1)) u1 (.a(din[1]), .b(din[2]), .clk(gclk), .y(y[1]),  .q(q[1]));
  mt_cell #(.INV(0)) u2 (.a(din[2]), .b(din[3]), .clk(gclk), .y(y[2]),  .q(q[2]));
  mt_cell #(.INV(1)) u3 (.a(din[3]), .b(din[0]), .clk(gclk), .y(y[3]),  .q(q[3]));

  mt_cell #(.INV(1)) u4 (.a(y[0]),   .b(y[1]),   .clk(gclk), .y(y[4]),  .q(q[4]));
  mt_cell #(.INV(0)) u5 (.a(y[1]),   .b(y[2]),   .clk(gclk), .y(y[5]),  .q(q[5]));
  mt_cell #(.INV(1)) u6 (.a(y[2]),   .b(y[3]),   .clk(gclk), .y(y[6]),  .q(q[6]));
  mt_cell #(.INV(0)) u7 (.a(y[3]),   .b(y[0]),   .clk(gclk), .y(y[7]),  .q(q[7]));

  mt_cell #(.INV(0)) u8 (.a(y[4]),   .b(q[0]),   .clk(gclk), .y(y[8]),  .q(q[8]));
  mt_cell #(.INV(1)) u9 (.a(y[5]),   .b(q[1]),   .clk(gclk), .y(y[9]),  .q(q[9]));
  mt_cell #(.INV(0)) u10(.a(y[6]),   .b(q[2]),   .clk(gclk), .y(y[10]), .q(q[10]));
  mt_cell #(.INV(1)) u11(.a(y[7]),   .b(q[3]),   .clk(gclk), .y(y[11]), .q(q[11]));

  mt_cell #(.INV(1)) u12(.a(y[8]),   .b(y[9]),   .clk(gclk), .y(y[12]), .q(q[12]));
  mt_cell #(.INV(0)) u13(.a(y[9]),   .b(y[10]),  .clk(gclk), .y(y[13]), .q(q[13]));
  mt_cell #(.INV(1)) u14(.a(y[10]),  .b(y[11]),  .clk(gclk), .y(y[14]), .q(q[14]));
  mt_cell #(.INV(0)) u15(.a(y[11]),  .b(y[8]),   .clk(gclk), .y(y[15]), .q(q[15]));

  integer cyc;
  reg [63:0] hash = 64'h14650fb0739d0383;

  initial begin
    #10;
    for (cyc = 0; cyc < 20; cyc = cyc + 1) begin
      din = (cyc * 5 + 3) & 4'hf;
      #10 clk = 1;
      #10 clk = 0;
      hash = (hash ^ {32'h0, y, q}) * 64'h100000001b3;
    end
    // Trigger one deliberate setup violation on u0/a near posedge clk
    #9.95 din = 4'b1010;
    #0.05 clk = 1;
    #10 clk = 0;
    hash = (hash ^ {32'h0, y, q}) * 64'h100000001b3;
    $display("MT_YAWNS_HASH=%016x y=%04x q=%04x", hash, y, q);
    $finish;
  end
endmodule
EOF

{
  echo '(DELAYFILE (SDFVERSION "3.0") (DESIGN "mt_top") (DIVIDER /) (TIMESCALE 1ps)'
  echo '  (CELL (CELLTYPE "mt_top") (INSTANCE)'
  echo '    (DELAY (ABSOLUTE'
  i=0
  while [ "$i" -lt 16 ]; do
    echo "      (INTERCONNECT u_clk/out_clk u${i}/clk (300:300:300))"
    i=$((i + 1))
  done
  echo '      (INTERCONNECT u0/y u4/a (260:260:260))'
  echo '      (INTERCONNECT u1/y u4/b (310:310:310))'
  echo '      (INTERCONNECT u1/y u5/a (270:270:270))'
  echo '      (INTERCONNECT u2/y u5/b (320:320:320))'
  echo '      (INTERCONNECT u2/y u6/a (280:280:280))'
  echo '      (INTERCONNECT u3/y u6/b (330:330:330))'
  echo '      (INTERCONNECT u3/y u7/a (290:290:290))'
  echo '      (INTERCONNECT u0/y u7/b (340:340:340))'
  echo '      (INTERCONNECT u4/y u8/a (250:250:250))'
  echo '      (INTERCONNECT u0/q u8/b (350:350:350))'
  echo '      (INTERCONNECT u5/y u9/a (260:260:260))'
  echo '      (INTERCONNECT u1/q u9/b (360:360:360))'
  echo '      (INTERCONNECT u6/y u10/a (270:270:270))'
  echo '      (INTERCONNECT u2/q u10/b (370:370:370))'
  echo '      (INTERCONNECT u7/y u11/a (280:280:280))'
  echo '      (INTERCONNECT u3/q u11/b (380:380:380))'
  echo '      (INTERCONNECT u8/y u12/a (260:260:260))'
  echo '      (INTERCONNECT u9/y u12/b (310:310:310))'
  echo '      (INTERCONNECT u9/y u13/a (270:270:270))'
  echo '      (INTERCONNECT u10/y u13/b (320:320:320))'
  echo '      (INTERCONNECT u10/y u14/a (280:280:280))'
  echo '      (INTERCONNECT u11/y u14/b (330:330:330))'
  echo '      (INTERCONNECT u11/y u15/a (290:290:290))'
  echo '      (INTERCONNECT u8/y u15/b (340:340:340))'
  echo '    ))'
  echo '  )'
  echo '  (CELL (CELLTYPE "mt_clkbuf") (INSTANCE u_clk)'
  echo '    (DELAY (ABSOLUTE (IOPATH in_clk out_clk (120:120:120) (120:120:120))))'
  echo '  )'
  i=0
  while [ "$i" -lt 16 ]; do
    da=$((110 + (i % 4) * 15))
    db=$((125 + (i % 4) * 15))
    dq=$((180 + (i % 4) * 10))
    echo "  (CELL (CELLTYPE \"mt_cell\") (INSTANCE u${i})"
    echo "    (DELAY (ABSOLUTE"
    echo "      (IOPATH a y (${da}:${da}:${da}) (${da}:${da}:${da}))"
    echo "      (IOPATH b y (${db}:${db}:${db}) (${db}:${db}:${db}))"
    echo "      (IOPATH (posedge clk) q (${dq}:${dq}:${dq}) (${dq}:${dq}:${dq}))"
    echo "    ))"
    echo "    (TIMINGCHECK (SETUPHOLD a (posedge clk) (400:400:400) (50:50:50)))"
    echo "  )"
    i=$((i + 1))
  done
  echo ')'
} > mt_top.sdf

nvc --std=2019 -a cells.sv
nvc -e --sv-engine=fast --sdf=mt_top=mt_top.sdf mt_top

nvc --threads=1 -r mt_top >out1.txt 2>err1.txt || true
# Tiny netlist auto-bypasses SVSIM-MT by default (1.00x single-thread fast path)
NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r mt_top >out_auto.txt 2>err_auto.txt || true
if grep -q "SVSIM-MT:" out_auto.txt; then
  echo "ERROR: tiny netlist should have auto-bypassed SVSIM-MT"
  exit 1
fi
# Force SVSIM-MT on small netlist to exercise YAWNS multi-thread execution
NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=2 -r mt_top >out2.txt 2>err2.txt || true
NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r mt_top >out4.txt 2>err4.txt || true

# Verify SVSIM-MT activated with positive delta_cut and epochs on T=2 and T=4
grep -E "SVSIM-MT: tiles=2 delta_cut=[1-9]" out2.txt
grep -E "SVSIM-MT: tiles=4 delta_cut=[1-9]" out4.txt

# Verify bit-exact hash parity across T=1, auto-bypass T=4, forced T=2, forced T=4
grep "^MT_YAWNS_HASH=" out1.txt >h1.txt
grep "^MT_YAWNS_HASH=" out_auto.txt >h_auto.txt
grep "^MT_YAWNS_HASH=" out2.txt >h2.txt
grep "^MT_YAWNS_HASH=" out4.txt >h4.txt
diff -u h1.txt h_auto.txt
diff -u h1.txt h2.txt
diff -u h1.txt h4.txt

# Verify identical timing-check violation count across T=1, auto-bypass T=4, T=2, T=4
grep -c "timing check violation" err1.txt >v1.txt
grep -c "timing check violation" err_auto.txt >v_auto.txt
grep -c "timing check violation" err2.txt >v2.txt
grep -c "timing check violation" err4.txt >v4.txt
test "$(cat v1.txt)" -ge 1
diff -u v1.txt v_auto.txt
diff -u v1.txt v2.txt
diff -u v1.txt v4.txt
