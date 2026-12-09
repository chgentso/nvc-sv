#!/bin/sh
set -xe

# M2 hosted NET & PATH stages in svsim (Step A):
# - Hosted NET stages (kernel-sourced clock + svsim-sourced data)
# - Hosted PATH stages (edge-sensitive FF, conditional BIT1/ifnone, vector)
# - PATHPULSE r < after exercising deep pending queue (depth > 1)
# - Zero + non-zero transition delays (after == 0 drops pending)
# - Force / release on hosted destination net
# - NVC_SVSIM_STAGE=0 (hostoff) parity, separate -e/-r, 3-engine parity

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE

cat >cells.sv <<'EOF2'
`timescale 1ns/1ps

module n_dff (input clk, input d, input en, output q);
  reg r = 1'b0;
  always @(posedge clk) if (en) r <= d;
  assign q = r;
  specify
    if (en) (posedge clk => (q : d)) = (4, 6);
    ifnone  (posedge clk => (q : d)) = (5, 7);
    specparam PATHPULSE$ = (1, 1);
  endspecify
endmodule

module n_buf (input a, output y);
  assign y = a;
  specify
    (a => y) = (6, 6);
    specparam PATHPULSE$ = (1, 1);
  endspecify
endmodule

module n_zero (input a, output y);
  assign y = a;
  specify
    (a => y) = (0, 5);
  endspecify
endmodule

module n_vec (input clk, input [3:0] d, output [3:0] q);
  reg [3:0] r = 4'b0;
  always @(posedge clk) r <= d;
  assign q = r;
  specify
    (posedge clk => (q : d)) = (3, 4);
  endspecify
endmodule
EOF2

cat >ann.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DESIGN "top")
  (DIVIDER .)
  (TIMESCALE 1ns)
  (CELL (CELLTYPE "n_dff")
    (INSTANCE u_ff1)
    (DELAY (ABSOLUTE
      (PORT clk (2:2:2))
      (PORT d (1:1:1))
    ))
  )
  (CELL (CELLTYPE "n_dff")
    (INSTANCE u_ff2)
    (DELAY (ABSOLUTE
      (PORT clk (3:3:3))
      (PORT d (2:2:2))
    ))
  )
  (CELL (CELLTYPE "n_buf")
    (INSTANCE u_pulse)
    (DELAY (ABSOLUTE
      (PORT a (1:1:1))
      (IOPATH a y (8:8:8) (8:8:8))
    ))
  )
  (CELL (CELLTYPE "n_zero")
    (INSTANCE u_zero)
    (DELAY (ABSOLUTE
      (PORT a (0:0:0) (2:2:2))
      (IOPATH a y (0:0:0) (5:5:5))
    ))
  )
  (CELL (CELLTYPE "n_vec")
    (INSTANCE u_vec)
    (DELAY (ABSOLUTE
      (PORT clk (2:2:2))
    ))
  )
)
EOF2

cat >tb.sv <<'EOF2'
`timescale 1ns/1ps

module top;
  reg clk = 0;
  reg d = 0;
  reg en = 1;
  reg p_in = 0;
  reg z_in = 0;
  reg [3:0] vd = 4'h0;

  wire q1, q2, p_mid, p_out, z_mid, z_out;
  wire [3:0] vq, vq2;

  // Chain of two FFs with hosted NET + PATH stages
  n_dff u_ff1 (.clk(clk), .d(d), .en(en), .q(q1));
  n_dff u_ff2 (.clk(clk), .d(q1), .en(en), .q(q2));

  // PATHPULSE r=1 < after=8: rapid 2ns pulses create depth > 1 pending queue
  n_buf u_pulse (.a(p_in), .y(p_mid));
  n_dff u_pff   (.clk(clk), .d(p_mid), .en(1'b1), .q(p_out));

  // Zero + non-zero transitions
  n_zero u_zero (.a(z_in), .y(z_mid));
  n_dff  u_zff  (.clk(clk), .d(z_mid), .en(1'b1), .q(z_out));

  // Multi-bit vector PATH stage feeding downstream vector FF
  n_vec u_vec  (.clk(clk), .d(vd), .q(vq));
  n_vec u_vec2 (.clk(clk), .d(vq), .q(vq2));

  // Sample in clocked process so internal stage destinations stay hosted
  always @(negedge clk)
    $display("%0t q1=%b q2=%b p_mid=%b p_out=%b z_mid=%b z_out=%b vq=%h vq2=%h",
             $time, q1, q2, p_mid, p_out, z_mid, z_out, vq, vq2);

  initial begin
    forever #10 clk = ~clk;
  end

  initial begin
    #2 d = 1; vd = 4'h5;
    // Rapid pulse train with width 2ns > reject 1ns and < delay 8ns -> depth > 1
    #1 p_in = 1;
    #2 p_in = 0;
    #2 p_in = 1;
    #2 p_in = 0;
    // Zero + non-zero transition test
    #5 z_in = 1;
    #3 z_in = 0;
    #1 z_in = 1;
    #15 d = 0; vd = 4'ha;
    // Force / release on hosted destination q1
    #5 force q1 = 1'b1;
    #20 release q1;
    #20 d = 1; vd = 4'hf;
    #40 $finish;
  end
endmodule
EOF2

nvc -a cells.sv tb.sv

# 1. Reference (--rtl-islands=off)
nvc --work=w_off --rtl-islands=off -a cells.sv tb.sv
nvc --work=w_off --rtl-islands=off -e --sdf=ann.sdf top
nvc --work=w_off --rtl-islands=off -r top > off.txt

# 2. Default (auto)
nvc --work=w_auto -a cells.sv tb.sv
nvc --work=w_auto -e --sdf=ann.sdf top
nvc --work=w_auto -r top > auto.txt

# 3. Fast (hosted stages ON, separate -e/-r)
nvc --work=w_fast --sv-engine=fast -a cells.sv tb.sv
nvc --work=w_fast --sv-engine=fast -e --sdf=ann.sdf top
NVC_SVSIM_RTSTATS=1 nvc --work=w_fast --sv-engine=fast -r top > fast.txt 2> fast.err

# 4. Fast with NVC_SVSIM_STAGE=0 (hostoff)
NVC_SVSIM_STAGE=0 nvc --work=w_fast --sv-engine=fast -r top > hostoff.txt

# Strip $finish / delta lines, compare exact sampled streams
grep -E '^[0-9]+ q1=' off.txt     > off.log
grep -E '^[0-9]+ q1=' auto.txt    > auto.log
grep -E '^[0-9]+ q1=' fast.txt    > fast.log
grep -E '^[0-9]+ q1=' hostoff.txt > hostoff.log

test -s off.log
diff -u off.log auto.log
diff -u off.log fast.log
diff -u off.log hostoff.log

# Verify hosted stages and deep pending queue (> 1) actually ran in fast mode
grep -E 'SVSIM-RT: stages total=[0-9]+ \(svsim=[1-9]' fast.err
grep -E 'depth_gt1=[1-9]' fast.err
grep -E 'max_depth=[2-9]|max_depth=[1-9][0-9]' fast.err
