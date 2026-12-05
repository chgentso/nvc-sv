`timescale 1ns/1ps

module svsim_fflut2_dff (
  output Q,
  input  C,
  input  CE,
  input  R,
  input  D
);
  reg q_r = 1'b0;
  always @(posedge C) begin
    if (R)
      q_r <= 1'b0;
    else if (CE)
      q_r <= D;
  end
  assign #(1) Q = q_r;
endmodule

module svsim_fflut2_lut #(parameter [3:0] INIT = 4'h6) (
  output O,
  input  I0,
  input  I1
);
  reg o_r;
  always @* o_r = INIT[{I1, I0}];
  assign O = o_r;
endmodule

module svsim_fflut2;
  reg clk = 0;
  reg rst = 0;
  reg ce  = 1;
  reg [1:0] d = 2'b00;
  wire [1:0] q;
  wire y;

  svsim_fflut2_dff u0 (.Q(q[0]), .C(clk), .CE(ce), .R(rst), .D(d[0]));
  svsim_fflut2_dff u1 (.Q(q[1]), .C(clk), .CE(ce), .R(rst), .D(d[1]));
  svsim_fflut2_lut #(4'h6) u_xor (.O(y), .I0(q[0]), .I1(q[1]));

  always #5 clk = ~clk;

  initial begin
    // Force q_r during early clock edges, then release and continue settling
    force u0.q_r = 1'b0;
    force u1.q_r = 1'b0;
    d = 2'b11;
    #12; $display("forced q=%b y=%b", q, y);
    #10; $display("forced2 q=%b y=%b", q, y);
    release u0.q_r;
    release u1.q_r;
    d = 2'b01;
    #10; $display("rel1 q=%b y=%b", q, y);
    d = 2'b11;
    #10; $display("rel2 q=%b y=%b", q, y);
    d = 2'b10;
    #10; $display("rel3 q=%b y=%b", q, y);
    $finish;
  end
endmodule
