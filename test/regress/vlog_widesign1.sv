// A signed literal wider than 64 bits in an unsigned expression is
// converted to unsigned and zero extended (IEEE 1800-2017 11.8.2); in a
// signed expression and as the only operand it is sign extended.
module vlog_widesign1_dut(input logic clk, input logic [3:0] u,
                          output logic [128:0] a, b, c, q, n,
                          output logic signed [128:0] s);
  logic signed [64:0] sv;
  assign sv = '1;
  assign a = u | sv;
  assign b = u | 65'sb11111111111111111111111111111111111111111111111111111111111111111;
  assign s = $signed(u) | 65'sb11111111111111111111111111111111111111111111111111111111111111111;
  assign n = 65'sb11111111111111111111111111111111111111111111111111111111111111111;
  always_comb c = u + 100'shf000000000000000000000000;
  always_ff @(posedge clk) q <= u ^ 70'sh20000000000000001;
endmodule

module vlog_widesign1;
  logic clk = 0;
  logic [3:0] u = 4'b1010;
  wire [128:0] a, b, c, q, n;
  wire signed [128:0] s;
  logic [128:0] k;
  vlog_widesign1_dut d(.*);
  initial begin
    k = u | 65'sb11111111111111111111111111111111111111111111111111111111111111111;
    #1 clk = 1;
    #1 $display("a %h", a);
    $display("b %h", b);
    $display("c %h", c);
    $display("q %h", q);
    $display("n %h", n);
    $display("s %h", s);
    $display("k %h", k);
    $display("e %h", 129'(u | 65'sb11111111111111111111111111111111111111111111111111111111111111111));
  end
endmodule
