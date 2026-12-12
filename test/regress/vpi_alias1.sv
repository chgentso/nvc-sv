module aliasv(.PLUS(w), .MINUS(w));
  inout [3:0] w;
  wire [3:0] w;
endmodule

module vpi_alias1;
  wire [3:0] a, b, c;
  reg en_a = 0, en_b = 0;
  reg [3:0] da = 4'h0, db = 4'h0;

  assign a = en_a ? da : 4'bz;
  assign b = en_b ? db : 4'bz;

  aliasv u1(.PLUS(a), .MINUS(b));
  aliasv u2(.PLUS(b), .MINUS(c));

  initial begin
    #1;
    en_a = 1; da = 4'hA;
    #2;
    en_a = 0; en_b = 1; db = 4'h5;
    #2;
    force c = 4'hF;
    #2;
    release c;
    #2;
    en_b = 0;
    #2;
    $finish;
  end
endmodule
