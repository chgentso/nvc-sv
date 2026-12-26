// Parallel svcore unit emission with identical shapes and standalone -e
// release of the persisted MIR (nodes released after .elab.mir is written).
module svcore_par1_cell(input logic clk, input logic [7:0] d,
                        output logic [7:0] q);
  logic [7:0] r;
  always_ff @(posedge clk) r <= d + 8'd3;
  always_comb q = r ^ d;
endmodule
module svcore_par1;
  logic clk;
  logic [7:0] d, q0, q1, q2, q3;
  svcore_par1_cell c0(clk, d, q0);
  svcore_par1_cell c1(clk, d, q1);
  svcore_par1_cell c2(clk, d, q2);
  svcore_par1_cell c3(clk, d, q3);
  initial begin
    clk = 0; d = 0;
    for (int i = 0; i < 12; i++) begin
      d = i * 13 + 5;
      #1 clk = 1;
      #1 clk = 0;
      $display("%0d %0d %0d %0d %0d", i, q0, q1, q2, q3);
    end
    $finish;
  end
endmodule
