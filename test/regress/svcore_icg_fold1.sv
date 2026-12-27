module svcore_icg_fold1_icg(
  input  logic clk_in,
  input  logic en,
  output logic clk_out
);
  logic en_l;
  always @(clk_in or en) begin
    if (!clk_in)
      en_l = en;
  end
  assign clk_out = clk_in & en_l;
endmodule

module svcore_icg_fold1_dut(
  input  logic       clk,
  input  logic       rst,
  input  logic       cg_en,
  input  logic [7:0] d,
  output logic [7:0] q_icg,
  output logic [7:0] q_quiet
);
  logic gclk;
  svcore_icg_fold1_icg u_icg(.clk_in(clk), .en(cg_en), .clk_out(gclk));

  always_ff @(posedge gclk) begin
    if (rst)
      q_icg <= 8'd0;
    else
      q_icg <= q_icg + d;
  end

  // Quiet register bank that rarely changes (exercises quiet-FF skip)
  always_ff @(posedge clk) begin
    if (rst)
      q_quiet <= 8'hA5;
    else if (d == 8'hFF)
      q_quiet <= q_quiet ^ 8'h0F;
  end
endmodule

module svcore_icg_fold1;
  logic       clk = 0, rst = 1, cg_en = 1;
  logic [7:0] d = 8'd1;
  logic [7:0] q_icg, q_quiet;

  svcore_icg_fold1_dut dut(clk, rst, cg_en, d, q_icg, q_quiet);
  always #5 clk = ~clk;

  integer k;
  initial begin
    @(posedge clk); #1;
    rst = 0;
    for (k = 0; k < 20; k = k + 1) begin
      cg_en = (k % 3 != 0);
      d = (k == 10) ? 8'hFF : k[7:0];
      @(posedge clk); #1;
      $display("K%0d %h %h", k, q_icg, q_quiet);
    end
    $finish;
  end
endmodule
