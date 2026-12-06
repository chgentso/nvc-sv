`timescale 1ns/1ps
primitive udpd_mx2 (y, d0, d1, s);
  output y; input d0, d1, s;
  table
    0 ? 0 : 0;
    1 ? 0 : 1;
    ? 0 1 : 0;
    ? 1 1 : 1;
    0 0 x : 0;
    1 1 x : 1;
  endtable
endprimitive

module udpd_lut (input a, b, c, output z);
  parameter [3:0] init = 4'h6;
  wire y, y0, y1, i0, i1, i2;
  buf g0 (i0, a);
  buf g1 (i1, b);
  buf g2 (i2, c);
  buf g3 (z, y);
  udpd_mx2 (y0, init[0], init[1], i0);
  udpd_mx2 (y1, init[2], init[3], i0);
  udpd_mx2 (y, y0, y1, i1);
endmodule

module svsim_udpdir1;
  reg a = 0, b = 0, c = 0; wire z;
  udpd_lut #(.init(4'h6)) u (a, b, c, z);
  initial begin
    #1 $display("z=%b", z); a = 1; #1 $display("z=%b", z); b = 1; #1 $display("z=%b", z); $finish;
  end
endmodule
