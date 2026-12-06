// With --2state=all an x or z bit of a literal that is an operand reads as 0
// in the kernel as in the RTL islands and svsim, so the comparison is true
module vlog_2state_xlit1;
   logic [3:0] s = 4'd5; logic [1:0] a; logic c;
   always_comb begin
      s = 0;
      if ((5'bzxzx0 < 12'sb000011110111)) s = 4'd9;
   end
   assign c = (5'bzxzx0 < 12'sb000011110111);
   initial #1 $display("s=%0d c=%b", s, c);
endmodule
