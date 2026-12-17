// An input port of the top-level module takes its default value
module vlog_top_default1(input logic a = 1, input int n = 42);
  initial begin
    #1;
    $display("%b %0d", a, n);
    if (a === 1'b1 && n == 42) $display("PASSED");
  end
endmodule
