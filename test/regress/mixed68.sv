// A module with module paths instantiated from VHDL (mixed68.vhd): the path
// delays are not applied and this is reported once for the module
`timescale 1ns/1ps
module mixed68_cell(output y, input a);
  buf (y, a);
  specify
    (a => y) = 2.0;
  endspecify
endmodule
