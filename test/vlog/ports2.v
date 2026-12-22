module ports4 (input i0, i1, output reg o1, o2, output o3);
  initial begin
    o1 = 1;
    o2 = 0;
    o3 = 1;    // Error
  end
endmodule // ports4

module ports5 (x, y, z);
  input x, y;    // OK
  output reg z;
endmodule // ports5

module ports6 (x, y, z);
  input [7:0]  x;    // OK
  output [3:0] y;    // OK
  wire [5:0]   y;    // Error
  input [x:0]  z;    // Error
endmodule // ports6

module ports7 (x, y, z, zz /* Error */);
  input x, y, z;     // OK
endmodule // ports7

module ports8 (input wire i0);
endmodule // ports8

module ports9 (input reg i0);
  assign i0 = 1;   // Error
endmodule // ports9

module ports10 (
  input            a,
  input wire       b,
  input wire [3:0] c,
  input logic      d,
  input wire logic e,
  input tri        f
);
  assign a = 1'b0;                  // OK
  assign (weak0, weak1) b = 1'b1;   // OK
  assign (weak0, weak1) c = 4'h5;   // OK
  assign d = 1'b1;                  // OK
  assign (weak0, weak1) e = 1'b0;   // OK
  assign f = 1'b0;                  // OK
endmodule // ports10

module ports11 (a, b, c);
  input      a;
  input wire b;
  input      c;
  wire       c;
  assign (weak0, weak1) a = 1'b0;   // OK
  assign (weak0, weak1) b = 1'b1;   // OK
  assign c = 1'b0;                  // OK
endmodule // ports11

module ports12 (
  input reg        v0,
  input reg [3:0]  v1,
  input var logic  v2,
  input var        v3,
  input int        v4,
  input bit        v5,
  input real       v6
);
  assign v0 = 1'b0;   // Error
  assign v1 = 4'h0;   // Error
  assign v2 = 1'b0;   // Error
  assign v3 = 1'b0;   // Error
  assign v4 = 0;      // Error
  assign v5 = 1'b0;   // Error
  assign v6 = 0.0;    // Error
endmodule // ports12

module ports13 (a, b);
  input reg a;
  input     b;
  reg       b;
  assign a = 1'b0;    // Error
  assign b = 1'b0;    // Error
endmodule // ports13
