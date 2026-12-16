module crashb_drvstr1;
   reg a = 0;
   wire x, y, z;
   not (strong0, weak1) g1 (x, a);
   bufif1 (weak0, strong1) g2 (y, a, 1'b1);
   assign (weak0, strong1) z = a;
   initial begin
      #1 $display("%b %b %b", x, y, z);
      a = 1;
      #1 $display("%b %b %b", x, y, z);
   end
endmodule
