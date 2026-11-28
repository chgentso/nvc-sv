set -xe

# Force and release of a clock that feeds RTL islands, through a late VPI
# client (test/vpi/vpi_probe.c): the forced clock net is the top-level
# register and the port nets of the leaf modules, the leaf registers and
# comb outputs are read and observed while the clock is forced, and after
# the release.  Every island mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d,
             output logic [3:0] q, output logic [3:0] n);
  logic [3:0] cnt = 4'd0;
  always_ff @(posedge clk) cnt <= cnt + d;
  assign q = cnt ^ 4'h5;
  always_comb n = ~cnt;
endmodule

module top;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  logic gclk;
  wire [3:0] q1, q2, n1, n2;
  assign gclk = clk & d[0];
  leaf u1 (.clk(clk), .d(d), .q(q1), .n(n1));
  leaf u2 (.clk(gclk), .d(d), .q(q2), .n(n2));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  initial #131 $finish;
endmodule
EOF

# The top clock is forced low across two edges, then high, then released;
# callbacks are attached while it is forced
export NVC_PROBE_SCRIPT='12:get:top.u1.cnt;18:force:top.clk:0;19:cb:top.u1.cnt;19:cb:top.u1.q;19:cb:top.n2;31:get:top.u1.cnt;31:get:top.u2.cnt;38:force:top.clk:1;44:get:top.u1.cnt;52:release:top.clk;53:get:top.u1.cnt;66:get:top.u2.cnt;66:get:top.u2.q;84:uncb:top.n2;100:scan'
probe_modes vpi_probe top t.sv

grep -q 'force top.clk ok' ref.log
grep -q 'cb top.u1.cnt' ref.log
grep -q 'P digest' ref.log
