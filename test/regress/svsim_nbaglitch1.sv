// A register assigned twice in one time step by a flip-flop under
// --sv-engine=fast (r0 <= 0; r0 <= 'x): each non-blocking assignment is an
// update event (IEEE 1800-2017 10.4.2), so r0 changes and changes back and
// the always @* block reading it runs, as with --rtl-islands=off.  The
// block reads a memory element with a variable index and stays a kernel
// process: the flip-flop must stay in the kernel too.

module svsim_nbaglitch1_dut(input logic clk, output logic [3:0] o);
  bit i;
  logic [2:0] r0;
  logic [5:0] mem0 [0:1];
  logic [3:0] s7;
  bit [1:0] r2;
  always @* begin
    s7 = {1'b0, r0};
    o = {mem0[i][0], 2'b10, r2[1]};
  end
  always_ff @(posedge clk) r2 <= r2 + 2'd1;   // A cone: the body runs under svsim
  always_ff @(posedge clk) begin
    r0 <= 3'b000;
    r0 <= 3'bxxx;
  end
endmodule

module svsim_nbaglitch1;
  logic clk = 0;
  wire [3:0] o;
  svsim_nbaglitch1_dut d(clk, o);
  always #5 clk = ~clk;
  always @(o) $display("%0t o=%b", $time, o);
  initial #30 $finish;
endmodule
