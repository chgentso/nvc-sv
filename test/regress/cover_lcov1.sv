module cover_lcov1_sv;
   int a, b;
   initial begin
      a = 1; b = 0;
      if (a == 1)
         b = 10;
      else
         b = 20;
      if (b != 10)
         $fatal(1, "mismatch");
      $display("PASSED");
   end
endmodule
