`timescale 1ns/1ps

module svsim_fflut1_dff #(parameter [0:0] INIT = 1'b0) (
  output Q,
  input  C,
  input  CE,
  input  R,
  input  D
);
  reg q_r = INIT;
  always @(posedge C) begin
    if (R)
      q_r <= 1'b0;
    else if (CE)
      q_r <= D;
  end
  assign #(1) Q = q_r;
endmodule

module svsim_fflut1_dff_ar #(parameter [0:0] INIT = 1'b0) (
  output Q,
  input  C,
  input  CE,
  input  CLR,
  input  D
);
  reg q_r = INIT;
  always @(posedge C or posedge CLR) begin
    if (CLR)
      q_r <= 1'b0;
    else if (CE)
      q_r <= D;
  end
  assign #(1) Q = q_r;
endmodule

module svsim_fflut1;
  reg clk = 0;
  reg rst = 1;
  reg clr = 0;
  reg ce  = 0;
  reg [3:0] d = 4'b0000;
  wire [3:0] q;
  wire q_ar;

  svsim_fflut1_dff #(1'b0) u0 (.Q(q[0]), .C(clk), .CE(ce), .R(rst), .D(d[0]));
  svsim_fflut1_dff #(1'b1) u1 (.Q(q[1]), .C(clk), .CE(ce), .R(rst), .D(d[1]));
  svsim_fflut1_dff #(1'b0) u2 (.Q(q[2]), .C(clk), .CE(ce), .R(rst), .D(d[2]));
  svsim_fflut1_dff #(1'b0) u3 (.Q(q[3]), .C(clk), .CE(ce), .R(rst), .D(d[3]));
  svsim_fflut1_dff_ar #(1'b0) u_ar (.Q(q_ar), .C(clk), .CE(ce), .CLR(clr), .D(d[0]));

  always #5 clk = ~clk;

  initial begin
    #12; $display("t0 q=%b ar=%b", q, q_ar);
    rst = 0; ce = 1; d = 4'b1011;
    #10; $display("t1 q=%b ar=%b", q, q_ar);
    // Hold CE=0 while D toggles: inputs change so FF arms, but state holds (fflut_skip)
    ce = 0; d = 4'b0100;
    #10; $display("t2 q=%b ar=%b", q, q_ar);
    d = 4'b1111;
    #10; $display("t3 q=%b ar=%b", q, q_ar);
    // Re-enable CE with X input -> fallback to exact 4-state
    ce = 1; d = 4'b1x01;
    #10; $display("t4 q=%b ar=%b", q, q_ar);
    // Recover from X
    d = 4'b0110;
    #10; $display("t5 q=%b ar=%b", q, q_ar);
    // Async clear mid-cycle
    #2; clr = 1;
    #2; $display("t6 q=%b ar=%b", q, q_ar);
    clr = 0; d = 4'b0111;
    #10; $display("t7 q=%b ar=%b", q, q_ar);
    // Sync reset
    rst = 1;
    #10; $display("t8 q=%b ar=%b", q, q_ar);
    $finish;
  end
endmodule
