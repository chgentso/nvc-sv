// Continuous assignments with a constant delay run by svsim: inertial
// cancellation of pulses shorter than the delay, a new value replacing a
// pending one, rise and fall delays, a real delay rounded to the time
// precision, a delayed clock, a chain of delays and a loop through a
// delay.  The output equals --rtl-islands=off.
`timescale 1ns/10ps

module svsim_delay1_dut #(parameter D = 4)
  (input a, b, en, output y_copy, y_expr, y_par, y_rf, y_real, y_chain,
   output ring, output reg [3:0] cnt);
  wire mid;
  assign #3 y_copy = a;
  assign #2 y_expr = a & ~b;
  assign #(D) y_par = a ^ b;
  assign #(2, 5) y_rf = b;
  assign #0.155 y_real = a;
  assign #1 mid = a | b;
  assign #1 y_chain = mid;
  assign #5 ring = en ? ~ring : 1'b0;
  wire clk_d;
  assign #1 clk_d = ring;
  initial cnt = 0;
  always @(posedge clk_d) cnt <= cnt + 1;
endmodule

module svsim_delay1;
  reg a = 0, b = 0, en = 0;
  wire y_copy, y_expr, y_par, y_rf, y_real, y_chain, ring;
  wire [3:0] cnt;

  svsim_delay1_dut u (a, b, en, y_copy, y_expr, y_par, y_rf, y_real,
                      y_chain, ring, cnt);

  initial
    $monitor("%t a=%b b=%b copy=%b expr=%b par=%b rf=%b real=%b chain=%b ring=%b cnt=%0d",
             $realtime, a, b, y_copy, y_expr, y_par, y_rf, y_real, y_chain,
             ring, cnt);

  always @(y_chain or y_rf or y_real)
    $display("%t event chain=%b rf=%b real=%b", $realtime, y_chain, y_rf,
             y_real);
  always @(posedge y_copy or negedge y_expr)
    $display("%t edge copy=%b expr=%b", $realtime, y_copy, y_expr);

  initial begin
    #10 a = 1;            // Passes everything
    #10 a = 0;
    #1  a = 1;            // Pulse shorter than the delays: filtered
    #1  a = 0;
    #10 b = 1;
    #1  b = 0;            // Shorter than the rise delay
    #10 b = 1;
    #6  b = 0;
    #3  b = 1'bx;
    #4  b = 1'bz;
    #4  b = 0;
    #10 a = 1'bx;
    #2  a = 1;            // Replaces the pending x
    #10 a = 0;
    #1.5 a = 1;           // Same value as the net before the delay passed
    #0.1 a = 0;
    #0.1 a = 1;
    #10 en = 1;           // Ring oscillator through the delay
    #43 en = 0;
    #20 $finish;
  end
endmodule
