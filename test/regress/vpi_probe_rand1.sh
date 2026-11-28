set -xe

# Seeded actions of the late-observer probe (test/vpi/vpi_probe.c) on a design
# with RTL islands in a hierarchy: 12 seeds of random reads, value-change
# callbacks registered and removed, and scans, at random times in the middle
# of the run.  Every island mode must log what --rtl-islands=off logs for
# every seed.

. "$TESTDIR/regress/probe_common.sh"

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module pr1_leaf (input logic clk, input logic rst, input logic [7:0] d, output logic [7:0] q, output logic [7:0] x);
  logic [7:0] acc;
  logic [7:0] mem [0:3];
  always_ff @(posedge clk) begin
    if (rst) acc <= 8'h00; else acc <= acc + d;
    mem[d[1:0]] <= acc;
  end
  always_comb q = acc ^ 8'h5a;
  assign x = mem[d[1:0]] + 8'd1;
endmodule
module pr1_mid (input logic clk, input logic rst, input logic [7:0] d, output logic [7:0] y);
  logic [7:0] a, b, c;
  logic gclk;
  assign gclk = clk & d[7];
  pr1_leaf u0 (.clk(clk), .rst(rst), .d(d), .q(a), .x(b));
  pr1_leaf u1 (.clk(gclk), .rst(rst), .d(a), .q(c), .x());
  always_comb y = a + b + c;
endmodule
module top;
  logic clk = 0, rst = 1;
  logic [7:0] d = 8'h01;
  logic [7:0] y;
  pr1_mid m (.clk(clk), .rst(rst), .d(d), .y(y));
  always #5 clk = ~clk;
  initial begin
    #12 rst = 0;
    repeat (20) begin #10 d = d * 8'd3 + 8'd1; end
    #1 $finish;
  end
endmodule
EOF

export NVC_PROBE_DRIVE=0
PROBE_SEEDS="1 2 3 4 5 6 7 8 9 10 11 12"
probe_modes vpi_probe top t.sv

grep -q '^=== seed 12' ref.log
test "$(grep -c '^P digest' ref.log)" = 12
