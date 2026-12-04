// A constant select of a concatenation of two-state values, also with
// --2state=all where every element is two-state (vlog_2state_concsel1.sh)
module vlog_2state_concsel1;
  bit a = 1, b = 0;
  bit [3:0] w = 4'b1010;
  logic l = 1;
  wire n = b;
  initial begin
    #1;
    if ({b, a}[0] !== 1'b1 || {w, a}[2:1] !== 2'b10 || {a, w}[4] !== 1'b1
        || {l, b}[1] !== 1'b1 || {n, a}[1] !== 1'b0)
      $display("FAILED");
    else
      $display("PASSED");
  end
endmodule
