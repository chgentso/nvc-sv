// Time-zero edges of clocks seen through a polarity select or an inverter
// (--sv-engine=core puts these flip-flops in the domain of the source
// clock): the derived net starts at x (0 when two-state) and its continuous
// assignment gives it an edge at time zero even when the source clock has
// no event then, as with a declaration initialiser.
module svcore_clkpol2_cell #(parameter NEG = 0) (input CLK, D, output Q);
  wire pc = CLK ^ NEG;
  reg q;
  always @(posedge pc) q <= D;
  assign Q = q;
endmodule
module svcore_clkpol2_inv (input CLK, D, output Q);
  wire nc = ~CLK;
  reg q;
  always @(posedge nc) q <= D;
  assign Q = q;
endmodule
module svcore_clkpol2_bit (input bit CLK, input D, output Q, R);
  bit nb, pb;
  assign nb = ~CLK;
  assign pb = CLK ^ 1'b0;
  reg q, r;
  always @(posedge nb) q <= D;
  always @(posedge pb) r <= D;
  assign Q = q;
  assign R = r;
endmodule
module svcore_clkpol2_dut (input clk0, clk1, input bit bclk0, bclk1,
                           input d, output [11:0] q);
  svcore_clkpol2_cell #(0) c0 (clk0, d, q[0]);
  svcore_clkpol2_cell #(1) c1 (clk0, d, q[1]);
  svcore_clkpol2_cell #(0) c2 (clk1, d, q[2]);
  svcore_clkpol2_cell #(1) c3 (clk1, d, q[3]);
  svcore_clkpol2_inv       i0 (clk0, d, q[4]);
  svcore_clkpol2_inv       i1 (clk1, d, q[5]);
  svcore_clkpol2_bit       b0 (bclk0, d, q[6], q[10]);
  svcore_clkpol2_bit       b1 (bclk1, d, q[7], q[11]);
  svcore_clkpol2_cell #(1) c4 (.CLK(), .D(d), .Q(q[8]));
  svcore_clkpol2_inv       i2 (.CLK(), .D(d), .Q(q[9]));
endmodule
module svcore_clkpol2;
  reg clk0 = 0, clk1 = 1;
  bit bclk0 = 0, bclk1 = 1;
  reg d = 1;
  wire [11:0] q;
  svcore_clkpol2_dut u (clk0, clk1, bclk0, bclk1, d, q);
  integer i;
  initial begin
    #1 $display("t0 %b", q);
    for (i = 0; i < 8; i = i + 1) begin
      d = i[0] ^ i[2];
      clk0 = ~clk0; clk1 = ~clk1; bclk0 = ~bclk0; bclk1 = ~bclk1;
      #1 $display("%0d %b", i, q);
    end
  end
endmodule
