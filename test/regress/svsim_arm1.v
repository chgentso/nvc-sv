`timescale 1ns/1ps

// Flops armed again and again before their edge (several inputs change
// in one cycle), flops on both clock edges, and a flop whose output
// nothing reads: armed once, never counted, never sampled

module svsim_arm1_dff (output Q, input C, R, D);
  reg q_r = 1'b0;
  always @(posedge C) q_r <= R ? 1'b0 : D;
  assign #(1) Q = q_r;
endmodule

module svsim_arm1_dffn (output Q, input C, R, D);
  reg q_r = 1'b0;
  always @(negedge C) q_r <= R ? 1'b0 : D;
  assign #(1) Q = q_r;
endmodule

module svsim_arm1_ddr (output reg Q, input C, R, D);
  initial Q = 1'b0;
  always @(posedge C or negedge C) Q <= R ? 1'b0 : D;
endmodule

module svsim_arm1_x3 #(parameter [7:0] INIT = 8'h96) (output O, input I0, I1, I2);
  reg o_r;
  always @* o_r = INIT[{I2, I1, I0}];
  assign O = o_r;
endmodule

module svsim_arm1;
  reg clk = 0, rst = 1;
  reg [3:0] in = 0;
  reg [15:0] lfsr = 16'h1d2b;
  wire t0, t1, t2, q0, q1, q2, q3, qd, unused_q;
  integer i;
  reg [31:0] h = 32'h811c9dc5;

  svsim_arm1_x3 #(8'h96) u0 (.O(t0), .I0(in[0]), .I1(in[1]), .I2(q2));
  svsim_arm1_x3 #(8'he8) u1 (.O(t1), .I0(t0), .I1(in[2]), .I2(q1));
  svsim_arm1_x3 #(8'h6a) u2 (.O(t2), .I0(t1), .I1(in[3]), .I2(qd));
  svsim_arm1_dff  f0 (.Q(q0), .C(clk), .R(rst), .D(t0));
  svsim_arm1_dff  f1 (.Q(q1), .C(clk), .R(rst), .D(t1));
  svsim_arm1_dffn f2 (.Q(q2), .C(clk), .R(rst), .D(t2));
  svsim_arm1_dffn f3 (.Q(q3), .C(clk), .R(rst), .D(q0));
  svsim_arm1_ddr  fd (.Q(qd), .C(clk), .R(rst), .D(t2));
  svsim_arm1_dff  fu (.Q(unused_q), .C(clk), .R(rst), .D(t1));

  always #5 clk = ~clk;

  initial begin
    for (i = 0; i < 300; i = i + 1) begin
      // Inputs change several times within a cycle: arms repeat
      @(posedge clk);
      if (i == 3) rst = 0;
      #2 in[0] = lfsr[0];
      #1 in[1] = lfsr[1]; in[2] = lfsr[2];
      @(negedge clk);
      #1 in[3] = lfsr[3]; in[0] = lfsr[4];
      #1 in[1] = lfsr[5];
      lfsr = {lfsr[14:0], lfsr[15] ^ lfsr[13] ^ lfsr[12] ^ lfsr[10]};
      h = (h ^ {23'd0, t0, t1, t2, q0, q1, q2, q3, qd, 1'b0}) * 32'h01000193;
      if (i % 60 == 0)
        $display("%0d in=%b t=%b%b%b q=%b%b%b%b qd=%b", i, in, t0, t1, t2,
                 q0, q1, q2, q3, qd);
    end
    $display("hash=%h", h);
    $finish;
  end
endmodule
