set -xe

# With a second leaf island clocked by a clock that a continuous assignment
# derives, the register output of the first leaf changes in the same delta
# cycle as with --rtl-islands=off (it changed one delta cycle later at some
# edges until c6321802).  Found with the late-observer probe.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d, output logic [3:0] q);
  logic [3:0] cnt = 4'd0;
  always_ff @(posedge clk) cnt <= cnt + d;
  assign q = cnt ^ 4'h5;
endmodule

module top;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  logic gclk;
  wire [3:0] q1, q2;
  assign gclk = clk & d[0];
  leaf u1 (.clk(clk), .d(d), .q(q1));
  leaf u2 (.clk(gclk), .d(d), .q(q2));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  always @(u1.cnt) $info("cnt=%h", u1.cnt);
  initial #61 $finish;
endmodule
EOF

probe_modes none top t.sv
