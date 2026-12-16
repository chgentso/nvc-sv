module crash27;
   initial randsequence (main)
      main : f(1);
      f(int) : { $display("f"); };
   endsequence
endmodule
