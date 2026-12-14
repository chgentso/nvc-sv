// Flip-flops clocked through a polarity select (CLK ^ NEG, as in a logic
// cell model) or through an inverter are in clock domains of CLK on the
// --sv-engine=core path; cells with an unconnected clock pin never trigger.
// Edges through x and z are those of IEEE 1800-2017 9.4.2.
module svcore_clkpol1_cell #(parameter NEG = 0) (input CLK, D, output Q);
  wire pc = CLK ^ NEG;
  reg q = 1'b0;
  always @(posedge pc) q <= D;
  assign Q = q;
endmodule
module svcore_clkpol1_inv (input CLK, D, output reg Q);
  wire nc;
  not n0 (nc, CLK);
  initial Q = 1'b0;
  always @(negedge nc) Q <= D;
endmodule
module svcore_clkpol1_dut (input clk, input [3:0] d, output [6:0] q);
  svcore_clkpol1_cell #(0) c0 (clk, d[0], q[0]);
  svcore_clkpol1_cell #(0) c1 (clk, d[1], q[1]);
  svcore_clkpol1_cell #(1) c2 (clk, d[2], q[2]);
  svcore_clkpol1_cell #(1) c3 (clk, d[3], q[3]);
  svcore_clkpol1_cell #(0) c4 (.CLK(), .D(d[0]), .Q(q[4]));
  svcore_clkpol1_cell #(1) c5 (.CLK(), .D(d[1]), .Q(q[5]));
  svcore_clkpol1_inv i0 (clk, d[2], q[6]);
endmodule
module svcore_clkpol1;
  reg clk; reg [3:0] d; wire [6:0] q;
  svcore_clkpol1_dut u (clk, d, q);
  integer i;
  initial begin
    clk = 0; d = 0;
    for (i = 0; i < 40; i = i + 1) begin
      d = i * 7 + 3;
      case (i % 8)
        0, 2, 4: clk = 1;
        1, 3, 5: clk = 0;
        6: clk = 1'bz;
        7: clk = (i % 16 == 7) ? 1'bx : 1'b1;
      endcase
      #1 $display("%b %b %b", clk, d, q);
    end
  end
endmodule
