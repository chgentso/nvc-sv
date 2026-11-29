// $finish in a delta cycle after a flip-flop cone of --sv-engine=fast
// sampled: the NBA region of that delta cycle still commits (a final block
// reads the register), as without the engine
module fin_dut(input logic clk, input logic [7:0] d, input logic x,
               output logic [7:0] q, output logic y);
  always_ff @(posedge clk) q <= d;
  assign y = x;
endmodule

module svsim_fin1;
  logic clk = 0, x = 0;
  logic [7:0] d = 8'h11;
  wire [7:0] q;
  wire y;
  fin_dut u(.clk, .d, .x, .q, .y);
  initial #5 clk <= 1;
  always @(posedge clk) x = 1;          // y settles after the processes
  always @(y) if ($time > 0) $finish;   // One delta cycle later
  final $display("final q=%h y=%b", q, y);
endmodule
