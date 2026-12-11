// Verilog levels of vhpi43: level 2 instantiates the VHDL entity of level
// 3, which instantiates the module of level 4 (vhpi43.vhd, vhpi/vhpi43.c)

module vhpi43_v1 (input logic [3:0] a, output logic [3:0] y);
   logic [3:0] v1n;
   assign v1n = a + 4'd1;
   vhpi43_e2 u2 (.x(v1n), .z(y));
endmodule

module vhpi43_v3 (input logic [3:0] b, output logic [3:0] c);
   logic [3:0] v3r;
   assign v3r = ~b;
   assign c = v3r;
   always @(c) $display("%0t level 4 c=%b", $time, c);
endmodule
