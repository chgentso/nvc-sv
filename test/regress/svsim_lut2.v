`timescale 1ns/1ps

module svsim_lut2_cell #(parameter [3:0] INIT = 4'h6) (
  output O,
  input  I0,
  input  I1
);
  reg o_r;
  always @* o_r = INIT[{I1, I0}];
  assign O = o_r;
endmodule

module svsim_lut2_dff (
  output Q,
  input  C,
  input  D
);
  reg q_r = 1'b0;
  always @(posedge C) q_r <= D;
  assign #(1) Q = q_r;
endmodule

module svsim_lut2;
  reg clk = 0;
  reg a = 0, b = 0, c = 0;
  wire n1, n2, n3, q;

  // Chain of LUTs whose internal nets n1, n2 are LUT-only (V1_ONLY + INLINE_MARK)
  svsim_lut2_cell #(4'h6) u1 (.O(n1), .I0(a),  .I1(b));
  svsim_lut2_cell #(4'h8) u2 (.O(n2), .I0(n1), .I1(c));
  svsim_lut2_cell #(4'he) u3 (.O(n3), .I0(n2), .I1(a));
  svsim_lut2_dff u_ff (.Q(q), .C(clk), .D(n3));

  always #5 clk = ~clk;

  initial begin
    #12; $display("t0 n1=%b n2=%b n3=%b q=%b", n1, n2, n3, q);
    a = 1; b = 0; c = 1;
    #10; $display("t1 n1=%b n2=%b n3=%b q=%b", n1, n2, n3, q);
    a = 1; b = 1; c = 1;
    #10; $display("t2 n1=%b n2=%b n3=%b q=%b", n1, n2, n3, q);
    // Inject X to trigger fallback + val1->arena flush
    a = 1'bx; b = 0; c = 1;
    #10; $display("t3 n1=%b n2=%b n3=%b q=%b", n1, n2, n3, q);
    a = 0; b = 1; c = 1;
    #10; $display("t4 n1=%b n2=%b n3=%b q=%b", n1, n2, n3, q);
    $finish;
  end
endmodule
