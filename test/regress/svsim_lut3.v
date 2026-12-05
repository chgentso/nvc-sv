`timescale 1ns/1ps

// Tables of one to six inputs and flops with few next-state inputs: the
// native evaluators read every input slot, the unused ones a known 0

module svsim_lut3_t1 #(parameter [1:0] INIT = 2'h1) (output O, input I0);
  reg o_r;
  always @* o_r = INIT[I0];
  assign O = o_r;
endmodule

module svsim_lut3_t3 #(parameter [7:0] INIT = 8'h96) (output O, input I0, I1, I2);
  reg o_r;
  always @* o_r = INIT[{I2, I1, I0}];
  assign O = o_r;
endmodule

module svsim_lut3_t5 #(parameter [31:0] INIT = 32'hcafe1234)
  (output O, input I0, I1, I2, I3, I4);
  reg o_r;
  always @* o_r = INIT[{I4, I3, I2, I1, I0}];
  assign O = o_r;
endmodule

module svsim_lut3_t6 #(parameter [63:0] INIT = 64'h0123456789abcdef)
  (output O, input I0, I1, I2, I3, I4, I5);
  reg o_r;
  always @* o_r = INIT[{I5, I4, I3, I2, I1, I0}];
  assign O = o_r;
endmodule

module svsim_lut3_dff (output Q, input C, R, D);
  reg q_r = 1'b0;
  always @(posedge C) q_r <= R ? 1'b0 : D;
  assign #(1) Q = q_r;
endmodule

module svsim_lut3_dffe (output Q, input C, R, CE, D);
  reg q_r = 1'b0;
  always @(posedge C) if (R) q_r <= 1'b0; else if (CE) q_r <= D;
  assign #(1) Q = q_r;
endmodule

module svsim_lut3;
  reg clk = 0, rst = 0;
  reg [5:0] in = 0;
  reg [15:0] lfsr = 16'hace1;
  wire o1, o3, o5, o6, n1, n3, q1, q2, q3;
  integer i, nx = 0;
  reg [31:0] h = 32'h811c9dc5;

  svsim_lut3_t1 #(2'h1)          u1 (.O(o1), .I0(in[0]));
  svsim_lut3_t3 #(8'h96)         u3 (.O(o3), .I0(in[1]), .I1(in[2]), .I2(o1));
  svsim_lut3_t5 #(32'hcafe1234)  u5 (.O(o5), .I0(in[0]), .I1(in[3]), .I2(in[4]),
                                     .I3(o3), .I4(q1));
  svsim_lut3_t6 #(64'h0123456789abcdef)
                                 u6 (.O(o6), .I0(o5), .I1(in[5]), .I2(in[1]),
                                     .I3(q2), .I4(o1), .I5(in[2]));
  svsim_lut3_t1 #(2'h2)          v1 (.O(n1), .I0(o6));
  svsim_lut3_t3 #(8'he8)         v3 (.O(n3), .I0(n1), .I1(o3), .I2(q3));
  svsim_lut3_dff  f1 (.Q(q1), .C(clk), .R(rst), .D(o6));
  svsim_lut3_dffe f2 (.Q(q2), .C(clk), .R(rst), .CE(in[3]), .D(n3));
  svsim_lut3_dffe f3 (.Q(q3), .C(clk), .R(rst), .CE(o5), .D(n1));

  always #5 clk = ~clk;

  initial begin
    for (i = 0; i < 400; i = i + 1) begin
      @(negedge clk);
      lfsr = {lfsr[14:0], lfsr[15] ^ lfsr[13] ^ lfsr[12] ^ lfsr[10]};
      in = lfsr[5:0];
      rst = (i % 37 == 6) || (i % 37 == 7);
      if (i % 37 == 5)
        in[i % 6] = 1'bx;   // Unknown input: the compiled cone decides
      #2;
      if (^{o1, o3, o5, o6, n1, n3, q1, q2, q3} === 1'bx)
        nx = nx + 1;
      else
        h = (h ^ {23'd0, o1, o3, o5, o6, n1, n3, q1, q2, q3}) * 32'h01000193;
      if (i % 50 == 0 || i % 37 == 5)
        $display("%0d in=%b o=%b%b%b%b n=%b%b q=%b%b%b", i, in, o1, o3, o5, o6,
                 n1, n3, q1, q2, q3);
    end
    $display("hash=%h unknown=%0d", h, nx);
    $finish;
  end
endmodule
