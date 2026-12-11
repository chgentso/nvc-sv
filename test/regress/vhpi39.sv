// Verilog part of vhpi39: a module instantiated as a VHDL component whose
// ports a VHPI tool reads, deposits and forces (vhpi39.vhd, vhpi/vhpi39.c)

module vhpi39_v (input logic a, input logic [7:0] b,
                 output logic y, output logic [7:0] z);
   assign y = a;
   assign z = b + 8'd1;
   always @(a, b) $display("%0t verilog a=%b b=%h", $time, a, b);
endmodule
