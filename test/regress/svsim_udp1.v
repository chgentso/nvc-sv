// Combinational UDPs and gate primitives in svsim (--sv-engine=fast)
primitive t_mux2 (o, d1, d0, s);
  output o;
  input d1, d0, s;
  table
    ? 1 0 : 1;
    ? 0 0 : 0;
    1 ? 1 : 1;
    0 ? 1 : 0;
    0 0 x : 0;
    1 1 x : 1;
  endtable
endprimitive

primitive t_and3 (o, a, b, c);
  output o;
  input a, b, c;
  table
    1 1 1 : 1;
    0 ? ? : 0;
    ? 0 ? : 0;
    ? ? 0 : 0;
  endtable
endprimitive

// Eleven inputs: the mask of the 0/1 combinations takes several words
primitive t_mux8 (o, d7, d6, d5, d4, d3, d2, d1, d0, s2, s1, s0);
  output o;
  input d7, d6, d5, d4, d3, d2, d1, d0, s2, s1, s0;
  table
    ? ? ? ? ? ? ? 1 0 0 0 : 1;
    ? ? ? ? ? ? ? 0 0 0 0 : 0;
    ? ? ? ? ? ? 1 ? 0 0 1 : 1;
    ? ? ? ? ? ? 0 ? 0 0 1 : 0;
    ? ? ? ? ? 1 ? ? 0 1 0 : 1;
    ? ? ? ? ? 0 ? ? 0 1 0 : 0;
    ? ? ? ? 1 ? ? ? 0 1 1 : 1;
    ? ? ? ? 0 ? ? ? 0 1 1 : 0;
    ? ? ? 1 ? ? ? ? 1 0 0 : 1;
    ? ? ? 0 ? ? ? ? 1 0 0 : 0;
    ? ? 1 ? ? ? ? ? 1 0 1 : 1;
    ? ? 0 ? ? ? ? ? 1 0 1 : 0;
    ? 1 ? ? ? ? ? ? 1 1 0 : 1;
    ? 0 ? ? ? ? ? ? 1 1 0 : 0;
    1 ? ? ? ? ? ? ? 1 1 1 : 1;
    // Missing select 111 with d7 = 0: x
    0 0 0 0 0 0 0 0 x x x : 0;
  endtable
endprimitive

module t_lut2 #(parameter [3:0] INIT = 4'h0) (output O, input I0, I1);
  reg [3:0] init_r = INIT;
  wire m0, m1;
  t_mux2 (m0, init_r[1], init_r[0], I0);
  t_mux2 (m1, init_r[3], init_r[2], I0);
  t_mux2 (O, m1, m0, I1);
endmodule

module t_buf (output O, input I);
  tri0 en_n = 1'b0;
  bufif0 B1 (O, I, en_n);
endmodule

module svsim_udp1_dut (input [3:0] a, input c, output [8:1] y, output y0, output y9,
                       output y10);
  wire n0, n1;
  t_lut2 #(4'h6) u0 (.O(n0), .I0(a[0]), .I1(a[1]));   // xor
  t_lut2 #(4'h8) u1 (.O(n1), .I0(a[2]), .I1(a[3]));   // and
  t_and3 g3 (y0, n0, n1, c);
  and  g0 (y[1], a[0], a[1], c);
  nand g1 (y[2], a[2], a[3]);
  or   (y[3], n0, n1);
  nor  (y[4], a[0], a[3]);
  xor  (y[5], a[1], a[2], c);
  xnor (y[6], n0, c);
  not  (y[7], a[2]);
  buf  (y[8], n1);
  t_buf ob (.O(y9), .I(n0));
  t_mux8 (y10, n1, a[3], 1'b0, c, a[2], n0, 1'b1, a[0], a[1], c, a[3]);
endmodule

module svsim_udp1;
  reg [3:0] a;
  reg c;
  wire [10:0] y;
  svsim_udp1_dut dut (.a(a), .c(c), .y(y[8:1]), .y0(y[0]), .y9(y[9]),
                      .y10(y[10]));
  integer i;
  initial begin
    a = 4'bxxxx; c = 1'bx;
    #1 $display("%t a=%b c=%b y=%b", $time, a, c, y);
    a = 4'b0z1x; c = 1'b1;
    #1 $display("%t a=%b c=%b y=%b", $time, a, c, y);
    for (i = 0; i < 40; i = i + 1) begin
      a = i[3:0] ^ (i >> 2); c = i[4] ^ i[0];
      #1 $display("%t a=%b c=%b y=%b", $time, a, c, y);
    end
    a = 4'b1x01;
    #1 $display("%t a=%b c=%b y=%b", $time, a, c, y);
    a = 4'bz101; c = 1'bz;
    #1 $display("%t a=%b c=%b y=%b", $time, a, c, y);
    $finish;
  end
endmodule
