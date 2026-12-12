// A Verilog module with two ports which are one net, a jumper, in a VHDL
// design: the VHDL signals it connects see one another
module jmp(.A(w), .B(w)); inout wire w; endmodule
