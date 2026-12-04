module vlog_fmt_strength1;
  wire a = 1'b1;
  wire b;
  wire c, d;
  wire e;
  wire f;
  reg [1:0] vec = 2'b10;
  assign (weak1, weak0) c = 1'b1;
  assign (weak1, weak0) d = 1'b0;
  assign (pull1, strong0) e = 1'b1;
  assign b = 1'bz;
  assign (supply1, supply0) f = 1'bx;
  wire vw[0:1];
  wire [1:0] bv;
  assign (weak1, weak0) vw = '{1'b1, 1'b0};
  assign (pull1, pull0) bv = 2'b10;
  supply1 s1;
  supply0 s0;
  initial begin
    #1;
    $display("a=%v b=%v c=%v d=%v e=%v f=%v", a, b, c, d, e, f);
    $display("s1=%v s0=%v", s1, s0);
    $display("array=%v %v bits=%v %v", vw[0], vw[1], bv[1], bv[0]);
    $display("reg=%v %v", vec[1], vec[0]);
    $display("plain %b %0d", bv[1], bv[0]);
  end
endmodule
