set -xe

# KNOWN DIFFERENCE (an island bug): release of a memory word that was forced
# through VPI.  --rtl-islands=off gives back the value the memory has by
# then, an island keeps the forced value.  The word is forced at 82 and
# released at 98 in a memory that a register writes in between.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d, output logic [3:0] n);
  logic [3:0] cnt = 4'd0;
  logic [3:0] mem [0:1];
  always_ff @(posedge clk) begin
    cnt <= cnt + d;
    mem[d[0]] <= cnt;
  end
  always_comb n = ~cnt + mem[d[0]];
endmodule

module top;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  wire [3:0] n1;
  leaf u1 (.clk(clk), .d(d), .n(n1));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  initial #141 $finish;
endmodule
EOF

export NVC_PROBE_SCRIPT='82:force:top.u1.mem[1]:1111;88:get:top.u1.n;98:release:top.u1.mem[1];99:get:top.u1.mem[1];110:get:top.u1.mem[1];125:scan'
probe_modes_xfail "release of a forced memory word" vpi_probe top t.sv
