// The one-bit result of a reduction or logical negation is extended to
// the width of the context before it is shifted (IEEE 1800-2023 11.6.1)
module vlog_redshift1;
  logic x = 1'bx;
  logic [3:0] v = 4'bxxxx;
  logic [3:0] u = 4'b0100;
  logic [3:0] n = 4'd3;
  logic [7:0] a, b, c, d, e, f, g, h;
  assign a = (!x) <<< 2;
  assign b = (!x) << 2;
  assign c = (!v) << 1;
  assign d = (&v) << 1;
  assign e = (x == 1'b1) << 1;
  assign f = (|u) << n;
  assign g = (!u) << 2;
  assign h = (~|u) << 1 | (^u) << 2 | (~^u) << 4;
  initial begin
    #1 $display("%b %b %b %b %b", a, b, c, d, e);
    $display("%b %b %b", f, g, h);
    $display("%b", 8'((|u) << 5));
    $display("%0d", ((&u) + 2'd3));
    $finish;
  end
endmodule
