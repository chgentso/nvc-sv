// First ANSI port without a direction is inout, "var" alone is logic
module sub (wire [31:0] a, b, c);
  assign c = a ^ b;
endmodule

module sub2 (output [3:0] a, var b, c, wire d);
  assign a = 1;
  assign d = 1;
  initial begin b = 1; c = 0; end
endmodule

module cmpb_ansi1;
  wire [31:0] a = 3, b = 5, c;
  wire [3:0] x;
  wire d;
  logic p, q;
  sub u1 (a, b, c);
  sub2 u2 (x, p, q, d);
  initial begin
    #1 $display("%0d %b %b %b %b", c, x, p, q, d);
  end
endmodule
