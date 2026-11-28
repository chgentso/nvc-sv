set -xe

# A late VPI client (test/vpi/vpi_probe.c) attaches to RTL islands after
# the simulation has started: reads of registers and combinational outputs
# that no one observes, value-change callbacks registered and removed at
# different times, and a viewer attaching to the whole design and leaving
# again.  Every island mode must log what --rtl-islands=off logs.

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

export NVC_PROBE_SCRIPT='12:get:top.u1.cnt;12:get:top.q2;19:cb:top.u1.cnt;19:cb:top.u1.q;19:cb:top.n2;31:get:top.u1.n;38:get:top.gclk;44:get:top.u2.cnt;52:uncb:top.u1.q;58:cball:;66:get:top.u2.q;70:scan;76:uncball:;84:uncb:top.n2;86:cb:top.u2.cnt;100:scan'
probe_modes vpi_probe top t.sv

grep -q 'cb top.u1.cnt' ref.log
grep -q 'cbreg top.u2.n ok' ref.log
grep -q 'P digest' ref.log
