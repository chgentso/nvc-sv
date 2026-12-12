module md_conflict(inout wire io, input wire e1, input wire e2,
                   inout wire wio, input wire we1, input wire we2);
  assign io = e1 ? 1'b1 : 1'bz;
  assign io = e2 ? 1'b0 : 1'bz;
  assign (weak1, weak0) wio = we1 ? 1'b1 : 1'bz;
  assign (weak1, weak0) wio = we2 ? 1'b0 : 1'bz;
endmodule
