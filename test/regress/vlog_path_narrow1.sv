`timescale 1ns/1ps

// Registered-output path cell with internal combinational logic (parameterized)
module np_reg_cell #(parameter integer USE_REG = 1)
  (output y, input clk, input a, input b);
  wire comb_y = a ^ b;
  reg q_r = 1'b0;
  always @(posedge clk)
    q_r <= comb_y;
  assign y = USE_REG ? q_r : comb_y;
  specify
    (posedge clk => (y : a)) = (0.3, 0.2);
    (a => y) = (0.1, 0.1);
    (b => y) = (0.2, 0.15);
  endspecify
endmodule

// Innocent combinational sibling that does not feed any path-bearing cell
module np_sibling_comb (output y, input a, input b);
  assign y = a & ~b;
endmodule

// Glitch-sensitive combinational path cell
module np_comb_path (output y, input a, input b);
  assign y = a | b;
  specify
    (a => y) = (0.1, 0.2);
    (b => y) = (0.25, 0.15);
  endspecify
endmodule

// Combinational kernel-resident path cell producing 0->1->0 and 0->1->0->1
// zero-delay glitches when x rises
module np_glt_src (output g_pulse, output g_dbl, output y, input x);
  wire nx = ~x;
  wire nnx = ~nx;
  assign g_pulse = x & nx;
  assign g_dbl = (x & nx) | nnx;
  assign y = x;
  specify
    (x => y) = (0.1, 0.1);
  endspecify
endmodule

// Path-bearing FF with async reset driven by glitching kernel logic
module np_ff_arst (output q, input c, input d, input ar);
  reg q_r = 1'b0;
  assign q = q_r;
  always @(posedge c or posedge ar)
    if (ar)
      q_r <= 1'b0;
    else
      q_r <= d;
  specify
    (posedge c => (q : d)) = (0.2, 0.2);
    (posedge ar => (q : 1'b0)) = (0.15, 0.15);
  endspecify
endmodule

// Path-bearing FF clocked by glitching kernel logic
module np_ff_gclk (output q, input gc, input d);
  reg q_r = 1'b0;
  assign q = q_r;
  always @(posedge gc)
    q_r <= d;
  specify
    (posedge gc => (q : d)) = (0.2, 0.2);
  endspecify
endmodule

module vlog_path_narrow1;
  reg clk = 0, a = 0, b = 0, x = 0, d = 0;
  wire y_reg, y_unreg, y_sib, y_comb;
  wire gp, gd, gy, q_arst, q_gclk;

  np_reg_cell #(.USE_REG(1)) u_reg   (y_reg,   clk, a, b);
  np_reg_cell #(.USE_REG(0)) u_unreg (y_unreg, clk, a, b);
  np_sibling_comb            u_sib   (y_sib,   a, b);
  np_comb_path               u_comb  (y_comb,  a, b);
  np_glt_src                 u_glt   (gp, gd, gy, x);
  np_ff_arst                 u_arst  (q_arst,  clk, d, gp);
  np_ff_gclk                 u_gclk  (q_gclk,  gd, d);

  always @(y_reg or y_unreg or y_sib or y_comb or q_arst or q_gclk)
    if ($realtime > 0)
      $display("%0.3f reg=%b unreg=%b sib=%b comb=%b arst=%b gclk=%b",
               $realtime, y_reg, y_unreg, y_sib, y_comb, q_arst, q_gclk);

  initial begin
    #5  a = 1; d = 1;
    #5  clk = 1;
    #5  clk = 0; b = 1;
    #5  x = 1;        // triggers 0->1->0 on gp (async reset) and 0->1->0->1 on gd
    #5  a = 0; d = 0;
    #5  clk = 1;
    #5  clk = 0; x = 0;
    #5  d = 1;
    #5  x = 1;        // second glitch pulse
    #5  clk = 1;
    #10 $finish;
  end
endmodule
