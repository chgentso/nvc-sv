module vlog_prop1;
  logic clk = 0, a = 0, b = 0, rst_n = 1;
  integer count = 20, seen = 0;
  always #5 clk = ~clk;
  always @(*)
    begin
      if (count >= 15) begin
        P1: assert property (@(posedge clk) disable iff (!rst_n) !(a && b));
      end
      seen = seen + 1;
    end
  initial begin
    #3 count = 16; #9 a = 1;
    #10 $display("seen=%0d", seen);
    $finish;
  end
endmodule
