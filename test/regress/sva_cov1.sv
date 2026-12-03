module sva_cov1_sub (
  input logic clk,
  input logic rst,
  input logic a,
  input logic b
);
  SubPass_A: assert property (@(posedge clk) disable iff (rst) a |-> b);
  SubCov_C:  cover property (@(posedge clk) disable iff (rst) a && b);
endmodule

module sva_cov1;
  logic clk = 1'b0;
  logic never_clk = 1'b0;
  logic rst = 1'b1;
  logic req = 1'b0;
  logic ack = 1'b0;
  logic en = 1'b0;
  logic valid = 1'b0;
  logic d_ok = 1'b1;
  logic u1_a = 1'b0, u1_b = 1'b0;
  logic u2_a = 1'b0, u2_b = 1'b0;

  int y = 0;
  wire integer w = y;
  int x_def = 0;
  int a_fin = 0, b_fin = 0;
  int imm_cov_act = 0;
  int exp_pass = 0, exp_fail = 0;

  always #5 clk = ~clk;

  sva_cov1_sub u1 (.clk, .rst, .a(u1_a), .b(u1_b));
  sva_cov1_sub u2 (.clk, .rst, .a(u2_a), .b(u2_b));

  // Concurrent assert, assume, cover property, cover sequence, zero-attempt
  ConcAssert_A: assert property (@(posedge clk) disable iff (rst) req |=> ack);
  ConcAssume_M: assume property (@(posedge clk) disable iff (rst) en |-> valid);
  ConcZero_A:   assert property (@(posedge never_clk) req |-> ack);

  CovProp_C: cover property (@(posedge clk) disable iff (rst) req |-> ack);
  CovSeq_C:  cover sequence (@(posedge clk) disable iff (rst) req ##1 ack);

  // Immediate assertions and covers (with and without action blocks)
  always @(posedge clk) begin
    if (!rst) begin
      ImmAssert_A:   assert (d_ok);
      ImmAssume_M:   assume (d_ok || !en);
      ImmCovPlain_C: cover (req && ack);
      ImmCovAct_C:   cover (req && !ack) imm_cov_act++;
    end
  end

  // Deferred immediate observed and final assertions/assumes/covers
  always @(y or w) begin
    DefObsGlitch_A: assert #0 (y == w);
  end
  always @(x_def) begin
    DefAssume_M: assume #0 (d_ok || !en);
    DefCov_C:    cover #0 (x_def == 1);
  end
  DefFinal_A: assert final (a_fin == b_fin);

  initial begin
    // Tick 1 (5ns): rst=1 (all concurrent directives disabled)
    @(negedge clk);
    rst = 1'b0;

    // 12ns glitch test on DefObsGlitch_A (must flush first evaluation)
    #2 y = 1;
    // Tick 2 (15ns): all idle/vacuous
    @(negedge clk);

    // Tick 3 (25ns): u1 passes + covers, u2 fails, en && valid passes
    req = 1'b1; ack = 1'b0; en = 1'b1; valid = 1'b1; d_ok = 1'b1;
    u1_a = 1'b1; u1_b = 1'b1;
    u2_a = 1'b1; u2_b = 1'b0;
    @(negedge clk);

    // Tick 4 (35ns): ConcAssert_A passes prev tick, ConcAssume_M/ImmAssert_A fail
    req = 1'b1; ack = 1'b1; en = 1'b1; valid = 1'b0; d_ok = 1'b0;
    u1_a = 1'b0; u1_b = 1'b0;
    u2_a = 1'b0; u2_b = 1'b0;
    @(negedge clk);

    // Disable ConcAssert_A new starts while pending attempt finishes failing
    $assertoff(0, ConcAssert_A);
    req = 1'b0; ack = 1'b0; en = 1'b0; valid = 1'b0; d_ok = 1'b1;
    x_def = 1;
    a_fin = 1;
    b_fin = 1;
    @(negedge clk);

    // Tick 6 (55ns) + Tick 7 (65ns): expect non-vacuous pass (req=1 at 55ns, ack=1 at 65ns)
    $asserton(0, ConcAssert_A);
    fork
      begin
        req = 1'b1; ack = 1'b0;
        @(negedge clk);
        req = 1'b0; ack = 1'b1;
        @(negedge clk);
        ack = 1'b0;
      end
      ExpectPass_E: expect (@(posedge clk) req |-> ##1 ack) exp_pass++; else exp_fail++;
    join

    // Tick 8 (75ns): expect vacuous pass (req=0 at 75ns)
    ExpectVac_E: expect (@(posedge clk) req |-> ##1 ack) exp_pass++; else exp_fail++;

    if (exp_pass != 2 || exp_fail != 0 || imm_cov_act != 2) begin
      $display("FAIL exp_pass=%0d exp_fail=%0d imm_cov_act=%0d",
               exp_pass, exp_fail, imm_cov_act);
      $finish;
    end
    $display("PASSED");
    $finish;
  end
endmodule
