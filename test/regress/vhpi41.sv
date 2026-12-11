// Verilog part of vhpi41: a module instantiated as a VHDL component whose
// nets and variables a VHPI tool reads, deposits, forces and watches
// (vhpi41.vhd, vhpi/vhpi41.c)

module vhpi41_v (d, q);
   input [3:0] d;
   output [3:0] q;
   wire [3:0]  d;
   logic [3:0] q;
   logic [3:0] r = 4'd5;
   wire [3:0]  s = r + d;
   logic       flag;
   wire        w = flag;
   logic [0:2] asc = 3'b100;
   integer     i = 7;
   real        x = 1.5;
   assign q = s;
endmodule
