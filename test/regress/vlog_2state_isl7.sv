// An asynchronous reset driven to its active value from time zero by a
// continuous assignment resets the flip-flops at time zero, also when the
// island of the assignment is not settled before time zero (its own reset
// is a net written by a continuous assignment)
module rst_sync(input clk, input pad_rst_b, output rst_b);
  wire async_b;
  reg  ff;
  assign async_b = pad_rst_b;
  always @(posedge clk or negedge async_b)
    if (!async_b) ff <= 1'b0;
    else ff <= 1'b1;
  assign rst_b = ff;
endmodule

module cmp_reg(input clk, input rst_b, output reg [31:0] r);
  always @(posedge clk or negedge rst_b)
    if (!rst_b) r <= 32'hffffffff;
    else r <= r;
endmodule

module vlog_2state_isl7;
  reg clk = 0, rst = 1;
  wire rst_b;
  wire [31:0] r;
  rst_sync s(clk, rst, rst_b);
  cmp_reg c(clk, rst_b, r);
  always #5 clk = ~clk;
  always @(negedge rst_b) $display("negedge rst_b at %0t", $time);
  initial begin
    #1 $display("t=1 r=%h", r);
    $finish;
  end
endmodule
