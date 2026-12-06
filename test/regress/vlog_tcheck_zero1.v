`timescale 1ns/100ps
// Timing checks whose limit is zero, written or through a specparam, never
// report and never change their notifier; the check with a limit of 1 does.
module tcz (input clk, d);
  reg n_s = 1'b0, n_h = 1'b0, n_r = 1'b0, n_v = 1'b0;
  specify
    specparam tSetup = (0.0);
    specparam tHold = 0;
    $setup(d, posedge clk, tSetup, n_s);
    $hold(posedge clk, d, tHold, n_h);
    $recovery(negedge d, posedge clk, 0.0, n_r);
    $hold(posedge clk, d, 1, n_v);
  endspecify
endmodule

module vlog_tcheck_zero1;
  reg clk = 0, d = 0;
  integer s = 0, h = 0, r = 0, v = 0;
  tcz u (clk, d);
  always @(u.n_s) s = s + 1;
  always @(u.n_h) h = h + 1;
  always @(u.n_r) r = r + 1;
  always @(u.n_v) v = v + 1;
  initial begin
    #10 clk = 1;
    d = 1;                    // At the clock edge: only the limit of 1 is violated (twice)
    #0.5 d = 0;
    #5 clk = 0;
    #5 d = 1;
    #10;
    if (s != 0 || h != 0 || r != 0 || v != 2)
      $display("FAILED: s=%0d h=%0d r=%0d v=%0d", s, h, r, v);
    else
      $display("PASSED");
    $finish;
  end
endmodule
