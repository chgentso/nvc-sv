module crash32;
   logic clk;
   clocking cb @(posedge clk);
      output q = nosuch;
   endclocking
endmodule
