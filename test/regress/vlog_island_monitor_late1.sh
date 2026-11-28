set -xe

# $monitor, $strobe and hierarchical reads that start after the simulation
# has started (observers of RTL island signals that appear late): register,
# comb and clock-gate outputs of leaf modules are first read at time 33 and
# later, $monitor is switched off and on, and another $monitor replaces it.
# Every island mode must print what --rtl-islands=off prints.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d,
             output logic [3:0] q, output logic [3:0] n);
  logic [3:0] cnt = 4'd0;
  logic [3:0] hist [0:3];
  always_ff @(posedge clk) begin
    cnt <= cnt + d;
    hist[d[1:0]] <= cnt;
  end
  assign q = cnt ^ 4'h5;
  always_comb n = ~cnt + hist[d[1:0]];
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
  initial begin
    #33 $monitor("%0t M1 cnt1=%h q1=%h n2=%h", $time, u1.cnt, q1, n2);
    #5 $display("%0t D cnt2=%h hist=%h", $time, u2.cnt, u2.hist[1]);
    #20 $monitoroff;
    #20 $monitoron;
    #10 $monitor("%0t M2 gclk=%b cnt2=%h", $time, gclk, u2.cnt);
    #3 $strobe("%0t S n1=%h q2=%h", $time, n1, q2);
    #40 $display("%0t E %h %h", $time, u1.hist[2], u2.hist[3]);
    #20 $finish;
  end
endmodule
EOF

probe_modes none top t.sv

grep -q ' M1 cnt1=' ref.log
grep -q ' M2 gclk=' ref.log
grep -q ' S n1=' ref.log
