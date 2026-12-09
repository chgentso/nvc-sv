#!/bin/sh
set -xe

# M3 replayable LUT/comb cones & staged flop sampling in svsim (Step B / D4+D5):
# - Neutral 4-input LUT cell with pull-normalizers + unbalanced mux tree + FF +
#   IOPATH + INTERCONNECT fully in svsim (exercises multi-depth replay &
#   staged flop sampling when clock and data coincide)
# - Single-process UDP path cell & single-assign path cell
# - Disqualifications:
#   (1) Time-0 reset order (path_stage_reset_all)
#   (2) force / release on cell nets
#   (3) VPI / HDL deposit (uvm_hdl_deposit) on cell nets
#   (4) Kernel process reader on P / destination
#   (5) Reconvergent unequal-depth cone (must stay in kernel)
# - Separate -e/-r (elab_mir:yes), NVC_SVSIM_STAGE=0 (hostoff), 3-engine parity

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE

cat >cells.sv <<'EOF2'
`timescale 1ns/1ps

// Neutral 4-input LUT + carry + FF cell (pull-normalizing net decls + 4-level mux tree)
module nl_lc #(
  parameter [15:0] LUT_INIT = 16'h0000,
  parameter [0:0]  NEG_CLK = 1'b0,
  parameter [0:0]  DFF_ENABLE = 1'b0
) (
  input  I0, I1, I2, I3, CLK, CEN, SR,
  output LO,
  output O
);
  wire I0_pd  = (I0  === 1'bz) ? 1'b0 : I0;
  wire I1_pd  = (I1  === 1'bz) ? 1'b0 : I1;
  wire I2_pd  = (I2  === 1'bz) ? 1'b0 : I2;
  wire I3_pd  = (I3  === 1'bz) ? 1'b0 : I3;
  wire SR_pd  = (SR  === 1'bz) ? 1'b0 : SR;
  wire CEN_pu = (CEN === 1'bz) ? 1'b1 : CEN;

  wire [7:0] lut_s3 = I3_pd ? LUT_INIT[15:8] : LUT_INIT[7:0];
  wire [3:0] lut_s2 = I2_pd ? lut_s3[7:4]    : lut_s3[3:0];
  wire [1:0] lut_s1 = I1_pd ? lut_s2[3:2]    : lut_s2[1:0];
  wire       lut_o  = I0_pd ? lut_s1[1]      : lut_s1[0];

  assign LO = lut_o;

  wire polarized_clk = CLK ^ NEG_CLK;
  reg o_reg = 1'b0;
  always @(posedge polarized_clk)
    if (CEN_pu)
      o_reg <= SR_pd ? 1'b0 : lut_o;

  assign O = DFF_ENABLE ? o_reg : lut_o;

  specify
    (I0  => O)  = (0:0:0, 0:0:0);
    (I1  => O)  = (0:0:0, 0:0:0);
    (I2  => O)  = (0:0:0, 0:0:0);
    (I3  => O)  = (0:0:0, 0:0:0);
    (I0  => LO) = (0:0:0, 0:0:0);
    (I1  => LO) = (0:0:0, 0:0:0);
    (I2  => LO) = (0:0:0, 0:0:0);
    (I3  => LO) = (0:0:0, 0:0:0);
    (CLK => O)  = (0:0:0, 0:0:0);
  endspecify
endmodule

// Single-process combinational UDP path cell
primitive nl_udp_mux2 (o, s, a, b);
  output o;
  input  s, a, b;
  table
    0 1 ? : 1;
    0 0 ? : 0;
    1 ? 1 : 1;
    1 ? 0 : 0;
    ? 1 1 : 1;
    ? 0 0 : 0;
  endtable
endprimitive

module nl_udpm (output o, input s, a, b);
  nl_udp_mux2 u0 (o, s, a, b);
  specify
    (s => o) = (0.3, 0.2);
    (a => o) = (0.2, 0.3);
    (b => o) = (0.4, 0.2);
  endspecify
endmodule

// Single-process continuous assign path cell
module nl_assign1 (output o, input a, b, c);
  assign o = (a ^ b) | (c & ~a);
  specify
    (a => o) = (0.2, 0.2);
    (b => o) = (0.3, 0.2);
    (c => o) = (0.2, 0.3);
  endspecify
endmodule

// Disqualification (5): reconvergent unequal-depth cone (must stay in kernel)
module nl_recon (output o, input i0, i1, i2);
  wire n1 = ~i0;
  wire n2 = ~n1;
  wire a  = n2 & i1;
  wire b  = ~i0 | i2;
  assign o = a ^ b;
  specify
    (i0 => o) = (0.2, 0.1);
    (i1 => o) = (0.1, 0.2);
    (i2 => o) = (0.3, 0.1);
  endspecify
endmodule

// Disqualification (4): cell with internal kernel process reader on P
module nl_kread (output o, input i0, i1);
  wire w0 = ~i0;
  wire w1 = w0 ^ i1;
  assign o = w1;
  integer kcnt = 0;
  always @(o) kcnt = kcnt + 1;
  specify
    (i0 => o) = (0.2, 0.2);
    (i1 => o) = (0.2, 0.2);
  endspecify
endmodule
EOF2

cat >ann.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DESIGN "top")
  (DIVIDER .)
  (TIMESCALE 1ns)
  (CELL (CELLTYPE "nl_lc")
    (INSTANCE u_lut)
    (DELAY (ABSOLUTE
      (PORT I0 (0.2:0.2:0.2))
      (PORT I1 (0.2:0.2:0.2))
      (PORT I2 (0.2:0.2:0.2))
      (PORT I3 (0.2:0.2:0.2))
      (IOPATH I0 LO (0.4:0.4:0.4) (0.4:0.4:0.4))
      (IOPATH I1 LO (0.4:0.4:0.4) (0.4:0.4:0.4))
      (IOPATH I2 LO (0.4:0.4:0.4) (0.4:0.4:0.4))
      (IOPATH I3 LO (0.4:0.4:0.4) (0.4:0.4:0.4))
      (IOPATH I0 O  (0.5:0.5:0.5) (0.5:0.5:0.5))
      (IOPATH I1 O  (0.5:0.5:0.5) (0.5:0.5:0.5))
      (IOPATH I2 O  (0.5:0.5:0.5) (0.5:0.5:0.5))
      (IOPATH I3 O  (0.5:0.5:0.5) (0.5:0.5:0.5))
    ))
  )
  (CELL (CELLTYPE "nl_lc")
    (INSTANCE u_ff)
    (DELAY (ABSOLUTE
      (PORT CLK (0.2:0.2:0.2))
      (PORT I0  (0.2:0.2:0.2))
      (PORT I1  (0.2:0.2:0.2))
      (PORT I2  (0.2:0.2:0.2))
      (PORT I3  (0.2:0.2:0.2))
      (PORT CEN (0.2:0.2:0.2))
      (PORT SR  (0.2:0.2:0.2))
      (IOPATH I0 LO (0.3:0.3:0.3) (0.3:0.3:0.3))
      (IOPATH I1 LO (0.3:0.3:0.3) (0.3:0.3:0.3))
      (IOPATH I2 LO (0.3:0.3:0.3) (0.3:0.3:0.3))
      (IOPATH I3 LO (0.3:0.3:0.3) (0.3:0.3:0.3))
      (IOPATH CLK O (0.4:0.4:0.4) (0.4:0.4:0.4))
    ))
  )
  (CELL (CELLTYPE "nl_lc")
    (INSTANCE u_frc)
    (DELAY (ABSOLUTE
      (PORT I0 (0.2:0.2:0.2))
      (PORT I3 (0.2:0.2:0.2))
      (IOPATH I0 O (0.4:0.4:0.4) (0.4:0.4:0.4))
      (IOPATH I3 O (0.4:0.4:0.4) (0.4:0.4:0.4))
    ))
  )
  (CELL (CELLTYPE "nl_lc")
    (INSTANCE u_dep)
    (DELAY (ABSOLUTE
      (PORT I0 (0.2:0.2:0.2))
      (PORT I3 (0.2:0.2:0.2))
      (IOPATH I0 O (0.4:0.4:0.4) (0.4:0.4:0.4))
      (IOPATH I3 O (0.4:0.4:0.4) (0.4:0.4:0.4))
    ))
  )
  (CELL (CELLTYPE "nl_udpm")
    (INSTANCE u_udp)
    (DELAY (ABSOLUTE
      (PORT s (0.2:0.2:0.2))
      (PORT a (0.2:0.2:0.2))
      (PORT b (0.2:0.2:0.2))
    ))
  )
  (CELL (CELLTYPE "nl_assign1")
    (INSTANCE u_asg)
    (DELAY (ABSOLUTE
      (PORT a (0.2:0.2:0.2))
      (PORT b (0.2:0.2:0.2))
      (PORT c (0.2:0.2:0.2))
    ))
  )
  (CELL (CELLTYPE "nl_recon")
    (INSTANCE u_rec)
    (DELAY (ABSOLUTE
      (PORT i0 (0.2:0.2:0.2))
      (PORT i1 (0.2:0.2:0.2))
      (PORT i2 (0.2:0.2:0.2))
    ))
  )
  (CELL (CELLTYPE "nl_kread")
    (INSTANCE u_krd)
    (DELAY (ABSOLUTE
      (PORT i0 (0.2:0.2:0.2))
      (PORT i1 (0.2:0.2:0.2))
    ))
  )
)
EOF2

cat >tb.sv <<'EOF2'
`timescale 1ns/1ps

typedef logic [31:0] hdl_data_t;
import "DPI-C" context function int uvm_hdl_deposit(string path, hdl_data_t value);

module top;
  reg clk = 0, a = 0, b = 0, c = 0, d = 0;
  wire lo_lut, o_lut, lo_ff, o_ff, o_frc, lo_frc, o_dep, lo_dep;
  wire o_udp, o_asg, o_rec, o_krd;

  // XOR(I0, I3): 16'h55AA -> when I0 & I3 toggle simultaneously,
  // intermediate depth-3 value flips (0->1->0), triggering multi-depth replay!
  nl_lc #(.LUT_INIT(16'h55AA), .DFF_ENABLE(1'b0)) u_lut (
    .I0(a), .I1(b), .I2(c), .I3(d),
    .CLK(1'b0), .CEN(1'b1), .SR(1'b0),
    .LO(lo_lut), .O(o_lut)
  );

  // Registered LC: CLK and I0/I3 arrive at the exact same ps (both PORT 0.2ns)
  nl_lc #(.LUT_INIT(16'h55AA), .DFF_ENABLE(1'b1)) u_ff (
    .I0(a), .I1(b), .I2(c), .I3(d),
    .CLK(clk), .CEN(1'b1), .SR(1'b0),
    .LO(lo_ff), .O(o_ff)
  );

  // Force / release target cell
  nl_lc #(.LUT_INIT(16'h55AA), .DFF_ENABLE(1'b0)) u_frc (
    .I0(a), .I1(1'b0), .I2(1'b0), .I3(d),
    .CLK(1'b0), .CEN(1'b1), .SR(1'b0),
    .LO(lo_frc), .O(o_frc)
  );

  // VPI/HDL deposit target cell
  nl_lc #(.LUT_INIT(16'h55AA), .DFF_ENABLE(1'b0)) u_dep (
    .I0(a), .I1(1'b0), .I2(1'b0), .I3(d),
    .CLK(1'b0), .CEN(1'b1), .SR(1'b0),
    .LO(lo_dep), .O(o_dep)
  );

  nl_udpm    u_udp (.o(o_udp), .s(a), .a(b), .b(c));
  nl_assign1 u_asg (.o(o_asg), .a(a), .b(b), .c(c));
  nl_recon   u_rec (.o(o_rec), .i0(a), .i1(b), .i2(c));
  nl_kread   u_krd (.o(o_krd), .i0(a), .i1(b));

  // Kernel process observer on all outputs (postponed per-step equality)
  initial begin
    $timeformat(-12, 0, "", 0);
    $monitor("T=%0t lut=%b ff=%b frc=%b dep=%b udp=%b asg=%b rec=%b krd=%b",
             $realtime, o_lut, o_ff, o_frc, o_dep, o_udp, o_asg, o_rec, o_krd);
  end

  integer dep_ok;

  initial begin
    // (1) Time-0 check
    #1;
    $display("S1 T=%0t lut=%b ff=%b udp=%b asg=%b rec=%b krd=%b",
             $time, o_lut, o_ff, o_udp, o_asg, o_rec, o_krd);

    // Trigger pending transaction on u_lut then simultaneous I0+I3 toggle
    // (0->1->0 glitch cancels/re-times pending 1!)
    a = 1; #0.2;
    // Now at t=1.2ns, a=1 arrived at u_lut at t=1.2ns, scheduling o_lut=1 at t=1.7ns.
    // Toggle a=0 and d=1 simultaneously at t=1.4ns (arrives at t=1.6ns, before 1.7ns!):
    // In kernel: I0(0) arrives at depth 3 -> lut_o=0, then I3(1) at depth 6 -> lut_o=1!
    #0.2; a = 0; d = 1;
    #2;

    // Simultaneous I0+I3 toggle from (0,1)->(1,0): output stays 1 overall,
    // intermediate value is 0 (1->0->1 glitch!)
    a = 1; d = 0;
    #2;

    // Staged flop sampling: clock rises at the EXACT same ps as data changes!
    // At t=5.4ns: a=0 (was 1) AND clk=1 simultaneously -> both arrive at 5.6ns.
    // polarized_clk (depth 1) must sample OLD lut_o (1), NOT new lut_o (0)!
    a = 0; clk = 1;
    #1; clk = 0;
    #1;
    // Next clock edge (data unchanged=0) must sample 0 (verifies re-arm!)
    clk = 1;
    #1; clk = 0;
    #1;

    // Single-process UDP, assign, reconvergent, kread stimulus
    a = 1; b = 1; c = 0;
    #2;
    a = 0; b = 1; c = 1;
    #2;

    // (2) force / release on cell net
    force u_frc.I0 = 1'b1;
    #1;
    $display("FRC1 T=%0t frc=%b", $time, o_frc);
    release u_frc.I0;
    #1;
    $display("FRC2 T=%0t frc=%b", $time, o_frc);

    // (3) VPI / HDL deposit on cell net
    dep_ok = uvm_hdl_deposit("top.u_dep.I0", 32'h1);
    #1;
    $display("DEP1 T=%0t ok=%0d dep=%b", $time, dep_ok, o_dep);
    dep_ok = uvm_hdl_deposit("top.u_dep.I0", 32'h0);
    #1;
    $display("DEP2 T=%0t ok=%0d dep=%b", $time, dep_ok, o_dep);

    $finish;
  end
endmodule
EOF2

nvc --work=w_off  -a cells.sv tb.sv -e --rtl-islands=off --sdf=ann.sdf top
nvc --work=w_fast -a cells.sv tb.sv -e --sv-engine=fast  --sdf=ann.sdf top
nvc --work=w_auto -a cells.sv tb.sv -e --sv-engine=auto  --sdf=ann.sdf top
nvc --work=w_isl  -a cells.sv tb.sv -e --sv-engine=islands --sdf=ann.sdf top

nvc --work=w_off  -r top | grep -v -e '^SVSIM' -e '^Path' > off.out
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_STATS=1 nvc --work=w_fast -r top > fast.raw 2>&1
NVC_SVSIM_STAGE=0 NVC_SVSIM_RTSTATS=1 nvc --work=w_fast -r top > hostoff.raw 2>&1
nvc --work=w_auto -r top | grep -v -e '^SVSIM' -e '^Path' > auto.out
nvc --work=w_isl  -r top | grep -v -e '^SVSIM' -e '^Path' > isl.out

grep -v -e '^SVSIM' -e '^Path' -e '^\*\* ' -e '^   Initial procedure' fast.raw > fast.out
grep -v -e '^SVSIM' -e '^Path' -e '^\*\* ' -e '^   Initial procedure' hostoff.raw > hostoff.out

diff -u off.out fast.out
diff -u off.out auto.out
diff -u off.out isl.out
diff -u off.out hostoff.out

# Verify M3 replays actually ran and hosted stages > 0
grep -E 'SVSIM-RT:.*replays=[1-9]' fast.raw
grep -E 'SVSIM-RT: adopt.*hosted=[1-9]' fast.raw
echo "PASS svsim_replay_m3"
