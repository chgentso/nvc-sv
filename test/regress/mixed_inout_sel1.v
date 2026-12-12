// An inout port connected to one bit of a vector is no alias: the VHDL
// inout vector keeps the converters of a plain inout port.  The bit is
// pulled down when nothing drives it.  A concatenation is an alias of the
// nets and still works with the inout converters of the hub.
module sub(inout wire p);
  pulldown(p);
endmodule

module wide(inout wire [1:0] q);
endmodule

module vbus(inout wire [3:0] d, inout wire [3:0] e);
  sub u(.p(d[1]));
  wide w(.q({e[3], e[2]}));
endmodule
