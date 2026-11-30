// A testbench driving requests with blocking assignments right after
// @(posedge clk) — through a direct input port, through a continuous
// assignment inside the DUT, through an always_comb cone, and through a
// continuous assignment in the testbench — must not be seen by svsim
// flip-flops sampled on that same clock edge, while combinational outputs
// still settle in the same time step and the next clock edge captures the
// new value (even when the flip-flop was skipped as unarmed on the first
// edge).  Also checks back-to-back blocking writes in the same delta and
// an async reset written after @(posedge clk).  Output equals --rtl-islands=off.

module bd_dut(
  input  logic       clk,
  input  logic       arst,
  input  logic       req_v_i,
  input  logic [7:0] req_d_i,
  input  logic       tb_w_i,
  output logic       q_v_o,
  output logic [7:0] q_direct_o,
  output logic [7:0] q_cont_o,
  output logic [7:0] q_comb_o,
  output logic       q_tbw_o,
  output logic [7:0] comb_o
);
  wire [7:0] cont_d;
  assign cont_d = req_d_i ^ 8'h5a;

  logic [7:0] comb_d;
  always_comb comb_d = req_v_i ? (req_d_i + 8'h01) : 8'h00;

  assign comb_o = req_d_i ^ 8'hff;

  always_ff @(posedge clk or posedge arst) begin
    if (arst) begin
      q_v_o      <= 1'b0;
      q_direct_o <= 8'h00;
      q_cont_o   <= 8'h00;
      q_comb_o   <= 8'h00;
      q_tbw_o    <= 1'b0;
    end
    else begin
      q_v_o      <= req_v_i;
      q_direct_o <= req_d_i;
      q_cont_o   <= cont_d;
      q_comb_o   <= comb_d;
      q_tbw_o    <= tb_w_i;
    end
  end
endmodule

module svsim_blockdep1;
  logic clk = 1'b0, arst = 1'b0;
  wire arst_w = arst;
  logic req_v = 1'b0;
  logic [7:0] req_d = 8'h00;
  wire tb_w = req_v;
  wire q_v, q_tbw;
  wire [7:0] q_direct, q_cont, q_comb, comb_y;

  always #5 clk = ~clk;

  bd_dut u(
    .clk, .arst(arst_w),
    .req_v_i(req_v), .req_d_i(req_d), .tb_w_i(tb_w),
    .q_v_o(q_v), .q_direct_o(q_direct), .q_cont_o(q_cont),
    .q_comb_o(q_comb), .q_tbw_o(q_tbw), .comb_o(comb_y)
  );

  initial begin
    // Let flops become unarmed across idle edges
    repeat (3) @(posedge clk);
    // Blocking write right after @(posedge clk) while flops were unarmed
    req_d = 8'h11;
    req_v = 1'b1;
    #0 $display("%0t #0 comb=%h qd=%h", $time, comb_y, q_direct);
    @(posedge clk);
    // Back-to-back blocking writes in the same delta
    req_v = 1'b0;
    req_d = 8'h22;
    req_v = 1'b1;
    @(posedge clk);
    req_v = 1'b0;
    req_d = 8'h33;
    @(posedge clk);
    // Async reset driven right after @(posedge clk)
    arst = 1'b1;
    @(posedge clk);
    arst = 1'b0;
    req_v = 1'b1;
    req_d = 8'h44;
    repeat (2) @(posedge clk);
    $finish;
  end

  always @(negedge clk)
    $display("%0t v=%b d=%h qv=%b qd=%h qc=%h qm=%h qw=%b y=%h",
             $time, req_v, req_d, q_v, q_direct, q_cont, q_comb, q_tbw, comb_y);
endmodule
