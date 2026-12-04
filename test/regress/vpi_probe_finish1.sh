set -xe

# Values read at the end of the simulation when $finish runs in the same
# time step as a clock edge are the same in every mode: the continuous
# assignment of the gated clock completes the delta cycle of $finish with
# and without islands.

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
  wire [3:0] q2;
  assign gclk = clk & d[0];
  leaf u2 (.clk(gclk), .d(d), .q(q2));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  initial #65 $finish;
endmodule
EOF

export NVC_PROBE_SCRIPT='30:get:top.gclk'
probe_modes vpi_probe top t.sv
