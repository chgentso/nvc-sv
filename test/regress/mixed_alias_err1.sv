// A jumper cannot connect to an inout port of a VHDL entity which a
// Verilog design instantiates: the value of that port is not the value
// of its drivers
module jmp(.A(w), .B(w)); inout wire w; endmodule

module mixed_alias_err1;
  wire a, b;
  vh u(.a(a), .b(b));
endmodule
