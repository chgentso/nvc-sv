module sub (o);
  parameter N = 8;
  output [N:0] o;
  wire [7:0] o;   // Inconsistent for the default N
  assign o = 0;
endmodule

module vlog_nansi_port_param2;
  wire [8:0] o;
  sub s (o);
endmodule
