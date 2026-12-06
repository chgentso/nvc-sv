// The name of a net declaration assignment is visible in its own expression.
module vlog_net_self_init1;
  reg a = 1'b0;
  wire w = w | a;
  initial begin
    #1;
    if (w !== 1'bx) $display("FAILED: w=%b", w);
    else $display("PASSED");
  end
endmodule
