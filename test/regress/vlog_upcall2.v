// No enclosing module declares the subroutine
module leaf(output reg [7:0] o);
  initial o = missing(4);
endmodule

module vlog_upcall2;
  wire [7:0] o;
  leaf l(o);
endmodule
