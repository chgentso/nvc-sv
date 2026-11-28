// Unary minus of a value with an unknown bit is all x (IEEE 1800-2023
// 11.4.3)
module vlog_negx1;
  logic [3:0] a = 4'b1x01;
  logic [3:0] p = 4'b0011;
  logic [99:0] w = {96'd0, 4'b0z00};
  logic [3:0] b, c;
  logic [99:0] d;
  assign c = -a;
  assign d = -w;
  initial begin
    #1 b = -a;
    $display("%b %b %b %b %b", -a, b, c, ~a + 4'd1, 4'd0 - a);
    $display("%b %b %h", -p, -(p + 4'd1), -w);
    $display("%h", d);
    $finish;
  end
endmodule
