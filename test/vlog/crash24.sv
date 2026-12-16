module crash24;
   initial begin
      import "DPI-C" function int f(int x);
      $display("%d", f(1));
   end
endmodule
