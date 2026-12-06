// A cone of a run of cones of one chunk function that follows a table
// evaluated natively must not be run by the run: the select inputs of the
// 6-input table come from two consecutive buffer cones, the second of which
// is a table too, and the first of which starts the run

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
module lut (input a, b, c, d, output z);
  wire y, i2, i3;
  buf g2 (i2, c); buf g3 (i3, d); assign z = y;
  mx4 (y, 1'b1, 1'b0, 1'b1, a, i3, i2);
endmodule
module svsim_lutrun1;
  reg [3:0] in = 0; wire z; integer n;
  lut u (in[0], in[1], in[2], in[3], z);
  initial begin
    for (n = 0; n < 40; n = n + 1) begin
      #1 $display("n=%0d in=%b z=%b", n, in, z);
      in = in * 5 + 3 + n;
    end
    $finish;
  end
endmodule
