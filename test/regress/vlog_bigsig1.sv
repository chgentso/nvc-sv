// A signal whose three value planes exceed 2 GiB (the 2-state array is
// 752 M bits): the arena allocation size must not overflow 32 bits
module vlog_bigsig1;
   bit [7:0] mem [0:93999999];
   bit [7:0] x;

   initial begin
      mem[5] = 8'hab;
      mem[93999999] = 8'hcd;
      x = mem[5] ^ mem[93999999];
      #1 $display("%h %h %h", mem[5], mem[93999999], x);
   end
endmodule
