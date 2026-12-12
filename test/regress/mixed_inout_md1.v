module md_pulldown(inout wire io, input wire e1);
  assign io = e1 ? 1'b1 : 1'bz;
  pulldown (io);
endmodule

module md_pullup(inout wire io, input wire e1);
  assign io = e1 ? 1'b0 : 1'bz;
  pullup (io);
endmodule

module md_two_drv(inout wire io, input wire e1, input wire e2);
  assign io = e1 ? 1'b1 : 1'bz;
  assign io = e2 ? 1'b0 : 1'bz;
endmodule
