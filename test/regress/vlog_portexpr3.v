// Two ports of a module which are the same net
module alias2(.PLUS(w), .MINUS(w));
  inout w;
  wire w;
endmodule

module vlog_portexpr3;
  wire x, y;
  alias2 u(x, y);
endmodule
