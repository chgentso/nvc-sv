`include "uvmsrc1_hdr.svh"

module uvmsrc1;
  initial begin
    $display("value %0d", `UVMSRC1_VALUE);
    $finish;
  end
endmodule
