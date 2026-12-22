module vlog_net_cycle_copy1_sub #(parameter P = 1) (s1, s2, a, b, y, w1);
   input s1, s2, a, b;
   output y;
   output w1;
   wire w2 = s1 ? a : (s2 ? w1 : b);
   wire w1 = w2 & P;
   assign y = w2;
endmodule

module vlog_net_cycle_copy1;
   reg s1, s2, a, b;
   wire y1, y0, w1a, w1b;

   vlog_net_cycle_copy1_sub #(.P(1)) u1(
      .s1(s1), .s2(s2), .a(a), .b(b), .y(y1), .w1(w1a));
   vlog_net_cycle_copy1_sub #(.P(0)) u0(
      .s1(s1), .s2(s2), .a(a), .b(b), .y(y0), .w1(w1b));

   initial begin
      s1 = 1'b1; s2 = 1'b0; a = 1'b1; b = 1'b0;
      #1;
      if (y1 !== 1'b1 || y0 !== 1'b1 || w1a !== 1'b1 || w1b !== 1'b0)
         $fatal(1, "case1: y1=%b y0=%b w1a=%b w1b=%b", y1, y0, w1a, w1b);
      s1 = 1'b0; s2 = 1'b0; a = 1'b1; b = 1'b0;
      #1;
      if (y1 !== 1'b0 || y0 !== 1'b0 || w1a !== 1'b0 || w1b !== 1'b0)
         $fatal(1, "case2: y1=%b y0=%b w1a=%b w1b=%b", y1, y0, w1a, w1b);
      s1 = 1'b0; s2 = 1'b1; a = 1'b0; b = 1'b1;
      #1;
      if (y0 !== 1'b0 || w1b !== 1'b0)
         $fatal(1, "case3: y0=%b w1b=%b", y0, w1b);
      $display("PASSED");
      $finish;
   end
endmodule
