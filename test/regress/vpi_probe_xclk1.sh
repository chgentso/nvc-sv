set -xe

# X, Z and zero-width pulses on a clock that feeds RTL islands (posedge and
# negedge registers, a clock-gate cell, a latch-free comb output), with a late
# VPI client attaching to the whole design in the middle of the glitches and
# reading values between them.  Every island mode must log what
# --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic en, input logic [3:0] d,
             output logic [3:0] qp, output logic [3:0] qn,
             output logic gck);
  logic [3:0] p = 4'd0;
  logic [3:0] n = 4'd0;
  always_ff @(posedge clk) p <= p + d;
  always_ff @(negedge clk) n <= n ^ d;
  assign qp = p ^ n;
  assign qn = ~p;
  assign gck = clk & en;
endmodule

module top;
  logic clk = 0;
  logic en = 1;
  logic [3:0] d = 4'd3;
  wire [3:0] qp, qn;
  wire gck;
  wire [3:0] qp2, qn2;
  wire gck2;
  leaf u1 (.clk(clk), .en(en), .d(d), .qp(qp), .qn(qn), .gck(gck));
  leaf u2 (.clk(gck), .en(1'b1), .d(d), .qp(qp2), .qn(qn2), .gck(gck2));

  initial begin
    #5 clk = 1;
    #5 clk = 0;
    #5 clk = 1;
    #5 clk = 0;
    // Zero-width pulses (a delta cycle wide) and unknown values
    #5 clk = 1; #0 clk = 0; #0 clk = 1; #0 clk = 0;
    #5 clk = 1'bx;
    #5 clk = 1;          // x -> 1
    #5 clk = 1'bz;
    #5 clk = 0;          // z -> 0
    #5 en = 0; d = 4'd5;
    #5 clk = 1; #5 clk = 0;
    #5 en = 1'bx;
    #5 clk = 1; #0 clk = 1'bx; #0 clk = 0;
    #5 en = 1; d = 4'd9;
    #5 clk = 1; #5 clk = 0;
    #5 clk = 1; #5 clk = 0;
    #5 $finish;
  end
endmodule
EOF

export NVC_PROBE_SCRIPT='8:get:top.u1.p;22:cball:;23:get:top.u1.qp;27:get:top.u2.p;33:scan;38:get:top.gck;47:scan;52:get:top.u1.n;57:uncball:;58:cb:top.u1.p;58:cb:top.u1.n;58:cb:top.gck2;73:scan;82:get:top.u2.n;96:scan'
probe_modes vpi_probe top t.sv

grep -q 'P digest' ref.log
grep -q ' get top.u1.p ' ref.log
