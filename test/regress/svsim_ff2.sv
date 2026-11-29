// Flip-flop cones of --sv-engine=fast: a register updated twice on one
// edge, to x and back to its old value, wakes an always @* block of the
// engine (each update that changes a variable is an event).  Compared
// with --rtl-islands=off.

module f2_glitch(input logic clk, output logic y);
  logic a = 1'b0;
  always @* y = !a;                     // Has not run before the glitch
  always @(posedge clk) begin
    a <= 1'bx;
    a <= 1'b0;
  end
endmodule

module svsim_ff2;
  logic clk = 0;
  wire y;

  f2_glitch ug(.clk, .y);

  initial begin
    #1 $display("%0t y=%b", $time, y);
    #1 clk = 1;
    #1 $display("%0t y=%b", $time, y);
    $finish;
  end
endmodule
