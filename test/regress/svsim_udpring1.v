// A ring of four cells: a sequential UDP flip-flop in the kernel fed by a
// lookup cell made of gates and combinational UDPs run by svsim

`timescale 1ns/1ps
primitive dff_u (q, d, ck, ce, clr);
  output q; reg q; input d, ck, ce, clr;
  table
    ? ? ? 1 : ? : 0;
    0 (01) 1 0 : ? : 0;
    1 (01) 1 0 : ? : 1;
    ? (01) 0 0 : ? : -;
    ? (?0) ? 0 : ? : -;
    * ? ? 0 : ? : -;
    ? ? * 0 : ? : -;
    ? ? ? (?0) : ? : -;
  endtable
endprimitive
primitive mx4 (o, i3, i2, i1, i0, s1, s0);
  output o; input i3, i2, i1, i0, s1, s0;
  table
    ? ? ? 1 0 0 : 1;
    ? ? ? 0 0 0 : 0;
    ? ? 1 ? 0 1 : 1;
    ? ? 0 ? 0 1 : 0;
    ? 1 ? ? 1 0 : 1;
    ? 0 ? ? 1 0 : 0;
    1 ? ? ? 1 1 : 1;
    0 ? ? ? 1 1 : 0;
  endtable
endprimitive
module ffc (input d, ck, cd, ce, output q);
  wire qb, i54, i53; reg qr;
  not n1 (i53, cd);
  and a1 (i54, d, i53);
  dff_u u (qb, i54, ck, ce, 1'b0);
  always @qb qr <= qb;
  buf (q, qr);
endmodule
module lut (input a, b, c, d, output z);
  parameter [15:0] init = 16'h0;
  wire y, y0, y1, y2, y3, i0, i1, i2, i3;
  buf g0 (i0, a); buf g1 (i1, b); buf g2 (i2, c); buf g3 (i3, d); buf g4 (z, y);
  mx4 (y3, init[15], init[14], init[13], init[12], i1, i0);
  mx4 (y2, init[11], init[10], init[9], init[8], i1, i0);
  mx4 (y1, init[7], init[6], init[5], init[4], i1, i0);
  mx4 (y0, init[3], init[2], init[1], init[0], i1, i0);
  mx4 (y, y3, y2, y1, y0, i3, i2);
endmodule
module svsim_udpring1;
  reg clk = 0, cd = 1, ce = 1; reg [3:0] in = 0; wire [3:0] q, l; integer n;
  genvar g;
  generate for (g = 0; g < 4; g = g + 1) begin : s
    lut #(.init(16'h6c96 ^ (g * 16'h1357))) u (q[(g+3)%4], q[(g+1)%4], in[g%4], in[(g+1)%4], l[g]);
    ffc f (l[g], clk, cd, ce, q[g]);
  end endgenerate
  always #5 clk = ~clk;
  initial begin
    #12 cd = 0;
    for (n = 0; n < 60; n = n + 1) begin
      @(posedge clk); #1 $display("n=%0d %b", n, q);
      in = in * 5 + 3; 
    end
    $finish;
  end
endmodule
