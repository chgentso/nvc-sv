// Flip-flop cones of --sv-engine=fast: a register updated twice on one
// edge, to x and back to its old value, wakes an always @* block of the
// engine (each update that changes a variable is an event), and an
// asynchronous reset driven by a continuous assignment sees the edge from
// x when the simulation starts.  Compared with --rtl-islands=off.

module f2_glitch(input logic clk, output logic y);
  logic a = 1'b0;
  always @* y = !a;                     // Has not run before the glitch
  always @(posedge clk) begin
    a <= 1'bx;
    a <= 1'b0;
  end
endmodule

module f2_rst(input logic clk, input logic other, output logic q);
  logic supp = 1'b0;
  logic rst_n;
  assign rst_n = other && supp;         // 0 at time 0: a negedge from x
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 1'b0;
    else        q <= 1'b1;
endmodule

module svsim_ff2;
  logic clk = 0, other;
  wire y, q;

  f2_glitch ug(.clk, .y);
  f2_rst ur(.clk, .other, .q);

  initial begin
    #1 $display("%0t y=%b q=%b", $time, y, q);
    #1 clk = 1;
    #1 $display("%0t y=%b q=%b", $time, y, q);
    $finish;
  end
endmodule
