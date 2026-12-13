// Sequential primitives on the --sv-engine=core path: edge columns, level
// rows (a latch and asynchronous clear), the * column, an initial value and
// x and z inputs.  Compared with the kernel.
primitive u_dff (q, d, c, r);
  output q; reg q;
  input d, c, r;
  table
    ? ? 1 : ? : 0;
    0 r 0 : ? : 0;
    1 r 0 : ? : 1;
    x r 0 : ? : x;
    ? f 0 : ? : -;
    * ? 0 : ? : -;
    ? ? x : 0 : x;
  endtable
endprimitive
primitive u_lat (q, d, g);
  output q; reg q;
  input d, g;
  table
    0 1 : ? : 0;
    1 1 : ? : 1;
    ? 0 : ? : -;
    0 x : 0 : 0;
    1 x : 1 : 1;
  endtable
endprimitive
primitive u_tog (q, c);
  output q; reg q;
  input c;
  initial q = 1'b0;
  table
    p : 0 : 1;
    p : 1 : 0;
    n : ? : -;
  endtable
endprimitive
primitive u_any (q, a, b);
  output q; reg q;
  input a, b;
  table
    ? ? : ? : 1;
    * 0 : ? : 0;
    0 * : ? : x;
  endtable
endprimitive
module svcore_udp2_dut (input d, c, r, g, output q1, q2, q3, q4);
  u_dff f (q1, d, c, r);
  u_lat l (q2, d, g);
  u_tog t (q3, c);
  u_any a (q4, d, r);
endmodule
module svcore_udp2;
  reg d = 0, c = 0, r = 1, g = 0;
  wire q1, q2, q3, q4;
  svcore_udp2_dut u (d, c, r, g, q1, q2, q3, q4);
  integer i;
  reg [31:0] seed = 32'h1234567;
  task rnd (output reg v);
    begin
      seed = seed * 1103515245 + 12345;
      case (seed[18:16] % 5)
        0: v = 0;
        1: v = 1;
        2: v = 1'bx;
        3: v = 1'bz;
        default: v = seed[3];
      endcase
    end
  endtask
  initial begin
    #1;
    for (i = 0; i < 400; i = i + 1) begin
      case (i % 4)
        0: rnd(d);
        1: rnd(c);
        2: rnd(r);
        3: rnd(g);
      endcase
      if (i > 20 && i % 7 == 0) r = 0;
      #1 $display("%0d dcrg=%b%b%b%b q=%b%b%b%b", i, d, c, r, g, q1, q2, q3, q4);
    end
    $finish;
  end
endmodule
