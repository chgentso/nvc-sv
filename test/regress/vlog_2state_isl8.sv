// --2state=islands: a variable whose bits flip-flops on different clocks
// write is written only by RTL processes and starts at 0 in every engine
module v2i8_sub (input c1, input c2, input [3:0] a, output [7:0] q);
  reg [7:0] d;
  always @(posedge c1) d[3:0] <= a;
  always @(posedge c2) d[7:4] <= a;
  assign q = d;
endmodule

module vlog_2state_isl8;
  reg c1 = 0, c2 = 0;
  reg [3:0] a = 5;
  wire [7:0] q;
  v2i8_sub s(c1, c2, a, q);
  initial begin
    #1 $display("d=%b q=%b", s.d, q);
    c1 = 1;
    #1 $display("d=%b q=%b", s.d, q);
    $finish;
  end
endmodule
