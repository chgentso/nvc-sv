// A net declared after its use in an expression is found under --relaxed
module vlog_fwdref1;
   wire [3:0] a;
   assign a = late + 4'd1;
   wire [3:0] late = 4'd5;

   reg [3:0] r;
   always @* r = later ^ 4'd3;
   reg [3:0] later;
   initial later = 4'd6;

   initial #1 $display("%0d %0d", a, r);
endmodule
