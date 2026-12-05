// Ports connected to concatenations of nets (the carry cells of a netlist
// connected bit by bit) are port links of svsim (--sv-engine=fast)
module t_carry4 (output [3:0] CO, output [3:0] O, input CI,
                 input [3:0] DI, input [3:0] S);
  wire [3:0] cfb;
  assign cfb = {CO[2:0], CI};
  assign O = S ^ cfb;
  assign CO = (S & cfb) | (~S & DI);
endmodule

module t_xor2 (output O, input I0, I1);
  assign O = I0 ^ I1;
endmodule

module svsim_link1_dut (input [7:0] a, b, output [7:0] sum, output cout,
                        output [1:0] w2);
  wire s0, s1, s2, s3, s4, s5, s6, s7;
  wire c0, c1, c2, c3, c4, c5, c6;
  wire o0, o1, o2, o3;
  wire [3:0] o_hi;
  wire m1, m2;

  // Propagate bits as separate nets, as a netlist names them
  t_xor2 x0 (.O(s0), .I0(a[0]), .I1(b[0]));
  t_xor2 x1 (.O(s1), .I0(a[1]), .I1(b[1]));
  t_xor2 x2 (.O(s2), .I0(a[2]), .I1(b[2]));
  t_xor2 x3 (.O(s3), .I0(a[3]), .I1(b[3]));
  t_xor2 x4 (.O(s4), .I0(a[4]), .I1(b[4]));
  t_xor2 x5 (.O(s5), .I0(a[5]), .I1(b[5]));
  t_xor2 x6 (.O(s6), .I0(a[6]), .I1(b[6]));
  t_xor2 x7 (.O(s7), .I0(a[7]), .I1(b[7]));

  t_carry4 lo (.CO({c3, c2, c1, c0}), .O({o3, o2, o1, o0}), .CI(1'b0),
               .DI(a[3:0]), .S({s3, s2, s1, s0}));
  t_carry4 hi (.CO({cout, c6, c5, c4}), .O(o_hi), .CI(c3),
               .DI({a[7:6], a[5], a[4]}), .S({s7, s6, s5, s4}));

  assign sum = {o_hi, o3, o2, o1, o0};

  // A part with another driver stays a kernel connection
  t_xor2 x8 (.O(m1), .I0(c1), .I1(c5));
  assign m2 = m1;
  t_carry4 two (.CO({w2, m1, m2}), .O(), .CI(c0), .DI(4'b1010),
                .S({s2, 1'b1, s6, s1}));
endmodule

module svsim_link1;
  reg [7:0] a, b;
  wire [7:0] sum;
  wire cout;
  wire [1:0] w2;
  svsim_link1_dut dut (.a(a), .b(b), .sum(sum), .cout(cout), .w2(w2));
  integer i;
  initial begin
    for (i = 0; i < 40; i = i + 1) begin
      a = i * 37; b = (i * 113) ^ (i << 3);
      #1 $display("%t %h + %h = %b %h w2=%b c=%b", $time, a, b, cout, sum, w2,
                  {dut.c6, dut.c5, dut.c4, dut.c3, dut.c2, dut.c1, dut.c0});
      if ({cout, sum} !== a + b)
        $display("FAILED");
    end
    a = 8'b1x00z011;
    #1 $display("%t %h + %h = %b %h w2=%b", $time, a, b, cout, sum, w2);
    $finish;
  end
endmodule
