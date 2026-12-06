`timescale 1ns/100ps
// A specparam declared inside a specify block is a constant that timing check
// limits can refer to, also with a packed range and several declarators.
module tcff (input clk, d);
  reg n_h = 1'b0, n_r = 1'b0;
  specify
    specparam [3:0] LIM_H = 1, LIM_R = 2;
    specparam PATHPULSE$ = (0.1, 0.2);
    specparam TH = 1.0, TR = 2.0;
    $hold(posedge clk, d, LIM_H, n_h);
    $recovery(negedge d, posedge clk, TR + LIM_R - TR, n_r);
  endspecify
endmodule

module vlog_specparam_tcheck1;
  reg clk, d;
  integer holds = 0;
  tcff u (clk, d);
  always @(u.n_h) holds = holds + 1;
  initial begin
    clk = 0; d = 0;
    #10 clk = 1;
    #0.5 d = 1;               // Hold violation 0.5 after the clock edge
    #5 clk = 0;
    #10;
    if (holds != 1) $display("FAILED: holds=%0d", holds);
    else $display("PASSED");
    $finish;
  end
endmodule
