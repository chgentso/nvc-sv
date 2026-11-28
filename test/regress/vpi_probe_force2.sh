set -xe

# KNOWN DIFFERENCE (an island bug): force and release of a net that a
# continuous assignment drives, here a gated clock that feeds a leaf island.
# After the release --rtl-islands=off keeps the forced value until the
# driver changes, an island computes the driver's value at once.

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
  initial #131 $finish;
endmodule
EOF

export NVC_PROBE_SCRIPT='58:force:top.gclk:1;66:get:top.u2.cnt;66:get:top.u2.q;76:release:top.gclk;77:get:top.u2.cnt;90:scan'
probe_modes_xfail "release of a forced continuous-assignment net" vpi_probe top t.sv
