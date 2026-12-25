`timescale 1ns/1ns
// Abort condition on a leading-delay sequence: the inner sequence's leaf at
// the abort tick must not be visible through the truncated history.
// Expected values: IEEE 1800-2017 16.12.14 (reject_on with a true abort
// condition fails; the operand is evaluated without the abort tick) and
// 16.12.1 (##[2:$] leading delay).
module svaabort2;
  logic clk = 0;
  bit a = 0, q = 0;
  int fails = 0;

  initial begin
    #4; a = 0; q = 0; #1; clk = 1; #5; clk = 0;  // tick 1
    #4; a = 0; q = 0; #1; clk = 1; #5; clk = 0;  // tick 2
    #4; a = 0; q = 0; #1; clk = 1; #5; clk = 0;  // tick 3
    #4; a = 0; q = 0; #1; clk = 1; #5; clk = 0;  // tick 4
    #4; a = 1; q = 1; #1; clk = 1; #5; clk = 0;  // tick 5 (abort)
    #4; a = 0; q = 0; #1; clk = 1; #5; clk = 0;  // tick 6
    #10;
    if (fails == 5) $display("PASSED");
    else $display("FAILED fails=%0d (expected 5)", fails);
    $finish;
  end

  p0: assert property (@(posedge clk) reject_on (a) ##[2:$] q)
    else fails++;
endmodule
