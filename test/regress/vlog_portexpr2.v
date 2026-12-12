// An inout port named by a port expression is connected to the net in
// the expression in both directions (IEEE 1800-2017 23.2.2.1)
module pass(.PIN(w));
  inout w;
  wire w;
endmodule

module drv(inout io, input en, input d);
  assign io = en ? d : 1'bz;
endmodule

module vlog_portexpr2;
  wire n;
  reg en = 1, d = 1;
  drv u(n, en, d);
  pass p(n);
  wire seen;
  assign seen = n;
  initial begin
    #1 $display("n=%b seen=%b", n, seen);
    d = 0;
    #1 $display("n=%b seen=%b", n, seen);
    en = 0;
    #1 $display("n=%b seen=%b", n, seen);
  end
endmodule
