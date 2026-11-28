set -xe

# Reads at time zero and in the first delta cycles, before the first clock
# edge: always_comb and continuous-assignment outputs of RTL islands settle
# at time zero, registers with and without initial values hold X or their
# initial value, and a callback registered at time zero reports the first
# change.  A VPI client reads everything at 0, 1 and 2 ns.  Every island
# mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d,
             output logic [3:0] q, output logic [3:0] n, output logic [3:0] k);
  logic [3:0] cnt = 4'd3;
  logic [3:0] raw;
  logic [3:0] mem [0:1];
  always_ff @(posedge clk) begin
    cnt <= cnt + d;
    raw <= d;
    mem[d[0]] <= cnt;
  end
  assign q = cnt ^ 4'h5;
  always_comb n = d + 4'd1;
  assign k = raw + mem[1];
endmodule

module top;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  wire [3:0] q, n, k;
  leaf u1 (.clk(clk), .d(d), .q(q), .n(n), .k(k));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  initial #26 $finish;
endmodule
EOF

export NVC_PROBE_SCRIPT='0:scan;0:cb:top.n;0:cb:top.q;1:scan;2:scan;7:scan'
probe_modes vpi_probe top t.sv

grep -q 'P digest' ref.log
