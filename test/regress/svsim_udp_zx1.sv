`timescale 1ns/1ns
// An input of a sequential UDP going from z to x is no change: z is x for
// the table (IEEE 1800-2017 29.6), so the table is not evaluated and the
// output holds.  With d reached through a glitch value (z, 1, x) the
// result is the same.
primitive udp_dff (q, d, c);
  output q;
  reg q;
  input d, c;
  table
    0 r : ? : 0;
    1 r : ? : 1;
    ? n : ? : -;
    * ? : b : -;
  endtable
endprimitive

module svsim_udp_zx1;
  reg clk = 0;
  reg a = 1'b1, s = 0, e = 0;
  wire d1 = s ? 1'bx : a;           // z to x directly
  wire d2 = s ? 1'bx : (e ? 1'b1 : a);   // may pass through 1
  wire q1, q2;
  udp_dff u1 (q1, d1, clk);
  udp_dff u2 (q2, d2, clk);
  initial begin
    #5 clk = 1;
    #5 a = 1'bz;
    #5 clk = 0;
    #1 $display("%0t q1=%b q2=%b", $time, q1, q2);
    s <= 1; e <= 1;
    #1 $display("%0t q1=%b q2=%b", $time, q1, q2);
    #10 clk = 1;
    #1 $display("%0t q1=%b q2=%b", $time, q1, q2);
    #5 $finish;
  end
endmodule
