set -xe

# Force and release through a late VPI client, then observing again: a
# register output, an always_comb variable, and a continuous-assignment net of RTL
# islands are forced, released and read, with value
# change callbacks attached before, during and after the force.  Every
# island mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d,
             output logic [3:0] q, output logic [3:0] n);
  logic [3:0] cnt = 4'd0;
  logic [3:0] mem [0:1];
  always_ff @(posedge clk) begin
    cnt <= cnt + d;
    mem[d[0]] <= cnt;
  end
  assign q = cnt ^ 4'h5;
  always_comb n = ~cnt + mem[d[0]];
endmodule

module top;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  wire [3:0] q1, n1;
  leaf u1 (.clk(clk), .d(d), .q(q1), .n(n1));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  initial #141 $finish;
endmodule
EOF

# Register output: force at 22, release at 38 (it keeps the forced value
# until the next clock edge), comb variable forced at 52 and released at 68,
# then everything observed again
export NVC_PROBE_SCRIPT='20:get:top.u1.cnt;22:force:top.u1.cnt:0111;24:cb:top.u1.cnt;24:cb:top.u1.q;30:get:top.u1.q;38:release:top.u1.cnt;41:get:top.u1.cnt;41:get:top.u1.q;52:force:top.u1.n:1010;53:cb:top.u1.n;60:get:top.n1;68:release:top.u1.n;69:get:top.u1.n;70:get:top.n1;105:uncb:top.u1.cnt;112:cball:;125:scan'
probe_modes vpi_probe top t.sv

grep -q 'force top.u1.cnt ok' ref.log
grep -q 'release top.u1.n ok' ref.log
