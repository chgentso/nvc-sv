// Combinational primitives on the --sv-engine=core path: first matching
// table row, x and z inputs, b and ? columns.
primitive mux2 (o, a, b, s);
  output o; input a, b, s;
  table
    0 ? 0 : 0;
    1 ? 0 : 1;
    ? 0 1 : 0;
    ? 1 1 : 1;
    0 0 x : 0;
    1 1 x : 1;
  endtable
endprimitive
primitive pb (o, a, b);
  output o; input a, b;
  table
    b 1 : 1;
    1 b : 0;
    x x : 1;
    ? ? : x;
  endtable
endprimitive
module svcore_udp1_dut (input a, b, s, output o, output o2, output o3);
  mux2 m (o, a, b, s);
  mux2 m2 (o2, o, b, s);
  pb p (o3, a, b);
endmodule
module svcore_udp1;
  reg a, b, s; wire o, o2, o3;
  svcore_udp1_dut d (a, b, s, o, o2, o3);
  integer i;
  initial begin
    for (i = 0; i < 81; i = i + 1) begin
      case (i % 3) 0: a = 0; 1: a = 1; 2: a = 1'bx; endcase
      case ((i/3) % 3) 0: b = 0; 1: b = 1; 2: b = 1'bz; endcase
      case ((i/9) % 3) 0: s = 0; 1: s = 1; 2: s = 1'bx; endcase
      #1 $display("%b%b%b %b %b %b", a, b, s, o, o2, o3);
    end
  end
endmodule
