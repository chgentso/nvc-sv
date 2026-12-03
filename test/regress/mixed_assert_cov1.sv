module mixed_assert_cov1_sv (
  input  logic clk,
  input  logic rst,
  input  logic req,
  input  logic ack,
  input  logic en,
  input  logic ok,
  input  logic sv_ok,
  input  logic vac_trg,
  input  logic vac_ok,
  output logic q_ack
);
  logic never_clk = 1'b0;

  SvConcAssert_A: assert property (@(posedge clk) disable iff (rst) req |=> ack);
  SvConcAssume_M: assume property (@(posedge clk) disable iff (rst) en |-> ok);
  SvConcVac_A:    assert property (@(posedge clk) disable iff (rst) vac_trg |-> vac_ok);
  SvConcZero_A:   assert property (@(posedge never_clk) req |-> ack);
  SvConcCov_C:    cover property (@(posedge clk) disable iff (rst) req && ack);

  always_ff @(posedge clk) begin
    q_ack <= ack;
    if (!rst) begin
      SvImmAssert_A: assert (sv_ok);
      SvImmCov_C:    cover (req && ack);
    end
  end
endmodule
