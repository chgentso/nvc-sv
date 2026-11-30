module fwdref1;
   wire [3:0] a;
   assign a = late + 4'd1;
   wire [3:0] late = 4'd5;
endmodule
