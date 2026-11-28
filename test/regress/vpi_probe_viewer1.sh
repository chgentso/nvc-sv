set -xe

# A waveform viewer started by a VPI client at time T: value-change
# callbacks on every signal of the design are registered in the middle of
# the run (at 35 ns, when the leaf islands have been running for a while),
# removed, and registered again later, with the values of the signals logged
# at each step.  The first value each callback reports and every change must
# be the ones --rtl-islands=off gives.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d,
             output logic [3:0] q, output logic [3:0] n);
  logic [3:0] cnt = 4'd0;
  logic [3:0] mem [0:1];
  logic [7:0] wide = 8'd0;
  always_ff @(posedge clk) begin
    cnt <= cnt + d;
    mem[d[0]] <= cnt;
    wide <= {wide[3:0], cnt};
  end
  assign q = cnt ^ 4'h5;
  always_comb n = ~cnt + mem[d[0]];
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

export NVC_PROBE_SCRIPT='35:scan;35:cball:;70:uncball:;71:scan;90:cball:;120:uncball:'
probe_modes vpi_probe top t.sv

grep -q 'cbreg top.u1.wide ok' ref.log
grep -q 'cb top.u2.cnt' ref.log
