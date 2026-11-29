// A hierarchical reference to a whole unpacked array has all its elements
module hierref_array1_sub;
   reg [7:0] r [0:3];
   initial begin
      #1 r = vlog_hierref_array1.init;
      $display("%h %h %h %h", r[0], r[1], r[2], r[3]);
      $display("eq=%b", r == vlog_hierref_array1.init);
      r[2] = 8'h00;
      $display("ne=%b", r != vlog_hierref_array1.init);
   end
endmodule

module vlog_hierref_array1;
   reg [7:0] init [0:3] = '{8'h5a, 8'h6b, 8'h7c, 8'h8d};
   hierref_array1_sub u();
endmodule
