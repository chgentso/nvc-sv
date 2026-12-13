`timescale 1ns/1ps
// A cell whose specify block has only zero module paths and zero-limit
// timing checks (the shape of a zero-delay library model) is part of a core
// region: nothing in the block can act without an SDF file.
module zcell (input a, b, clk, output o, output reg q);
  assign o = a & b;
  always @(posedge clk) q <= o;
  specify
    (a => o) = (0:0:0, 0:0:0);
    (b => o) = 0;
    $setuphold(posedge clk, a, 0:0:0, 0:0:0);
    $width(posedge clk, 0);
  endspecify
endmodule
// A path with a delay is a module path in the kernel: this one stays out
module dcell (input a, output o);
  assign o = ~a;
  specify
    (a => o) = 2;
  endspecify
endmodule
module svcore_specify1_dut (input a, b, clk, output o, output q, output d);
  zcell c (a, b, clk, o, q);
endmodule
module svcore_specify1;
  reg a = 0, b = 0, clk = 0;
  wire o, q, d;
  svcore_specify1_dut u (a, b, clk, o, q, d);
  dcell dc (a, d);
  always #5 clk = ~clk;
  initial begin
    #1 a = 1; b = 1;
    #10 a = 0;
    #10 a = 1'bx;
    #10 b = 0;
    #10 $finish;
  end
  always @(o or q or d) $display("%0t o=%b q=%b d=%b", $time, o, q, d);
endmodule
