// The inputs of a primitive instance do not drive the nets they are
// connected to: an output port connected to such a net is collapsed onto
// it, so svsim needs no kernel process between them
primitive t_inv (o, i);
  output o;
  input i;
  table
    0 : 1;
    1 : 0;
  endtable
endprimitive

module t_cell (output O, input I);
  t_inv (O, I);
endmodule

module t_src (output Q, input D);
  reg q_r = 1'b0;
  always @(D) q_r = D;
  assign Q = q_r;
endmodule

module svsim_udpin1_dut (input [3:0] d, output [3:0] y);
  wire [3:0] q;
  t_src s0 (.Q(q[0]), .D(d[0]));
  t_src s1 (.Q(q[1]), .D(d[1]));
  t_src s2 (.Q(q[2]), .D(d[2]));
  t_src s3 (.Q(q[3]), .D(d[3]));
  t_cell c0 (.O(y[0]), .I(q[0]));
  t_cell c1 (.O(y[1]), .I(q[1]));
  t_cell c2 (.O(y[2]), .I(q[2]));
  t_cell c3 (.O(y[3]), .I(q[3]));
endmodule

module svsim_udpin1;
  reg [3:0] d = 4'b0000;
  wire [3:0] y;
  svsim_udpin1_dut dut (.d(d), .y(y));
  integer i;
  initial begin
    for (i = 0; i < 6; i = i + 1) begin
      #1 d = i * 5;
      #1 $display("%t d=%b y=%b", $time, d, y);
    end
    $finish;
  end
endmodule
