// A constant wider than a library file block is written and read back
package vlog_bigconst1_pkg;
   localparam bit [499999:0] big = ~500000'd0 ^ 500000'd5;
endpackage

module vlog_bigconst1;
   import vlog_bigconst1_pkg::*;
   initial begin
      $display("%h %b %b", big[7:0], big[499999], big[250000]);
      $display("%0d", $countones(big));
   end
endmodule
