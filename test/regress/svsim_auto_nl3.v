`timescale 1ns/1ps
// Leaf cells that are made of another small cell: a wrapper with a few
// gates around a core
module nl3_core (output y, input a, b);
  assign y = a ^ b;
endmodule

module nl3_cell (output q, input a, b, c);
  wire t, u;
  nl3_core core (t, a, b);
  assign u = t & ~c;
  assign q = u | (a & c);
endmodule

module svsim_auto_nl3_dut (input [7:0] a, b, c, output [7:0] q);
  nl3_cell u0 (q[0], a[0], b[0], c[0]);
  nl3_cell u1 (q[1], a[1], b[1], c[1]);
  nl3_cell u2 (q[2], a[2], b[2], c[2]);
  nl3_cell u3 (q[3], a[3], b[3], c[3]);
  nl3_cell u4 (q[4], a[4], b[4], c[4]);
  nl3_cell u5 (q[5], a[5], b[5], c[5]);
  nl3_cell u6 (q[6], a[6], b[6], c[6]);
  nl3_cell u7 (q[7], a[7], b[7], c[7]);
endmodule

module svsim_auto_nl3;
  reg [7:0] a = 8'h3c, b = 8'ha5, c = 8'h0f;
  wire [7:0] q;
  integer i;
  svsim_auto_nl3_dut dut (a, b, c, q);
  initial begin
    for (i = 0; i < 6; i = i + 1) begin
      #1 $display("t=%0t q=%b", $time, q);
      a = a * 5 + 8'h11; b = b + 8'h33; c = {c[6:0], c[7] ^ c[3]};
    end
    $finish;
  end
endmodule
