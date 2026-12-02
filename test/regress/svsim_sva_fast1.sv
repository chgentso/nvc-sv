// Concurrent SVA C-cones in svsim: ASSERT_KNOWN (!$isunknown), |->, |=>,
// ##1 / ##2, cover property (with & without pass action), and unpublished
// internal sampled signals staying inside svsim storage.

module svsim_sva_fast1_dut (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic       req_i,
  input  logic       gnt_i,
  input  logic [7:0] din_i,
  output logic [7:0] dout_o
);
  // Internal unpublished signals read only by RTL cones + concurrent SVA
  logic [7:0] stage1_q, stage2_q;
  logic [7:0] comb_secret;
  logic       req_d1_q;

  assign comb_secret = stage1_q ^ 8'h5a;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      stage1_q <= 8'h00;
      stage2_q <= 8'h00;
      req_d1_q <= 1'b0;
      dout_o   <= 8'h00;
    end else begin
      stage1_q <= din_i;
      stage2_q <= stage1_q;
      req_d1_q <= req_i;
      dout_o   <= gnt_i ? stage2_q : (stage2_q ^ 8'h01);
    end
  end

  // 1. OpenTitan-style ASSERT_KNOWN on unpublished internal signal
  KnownStage1_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                  !$isunknown(stage1_q))
                 else $display("FAIL KnownStage1_A @%0t", $time);

  // 2. Same-cycle |-> implication on unpublished comb net
  ImplyNow_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               req_i |-> (comb_secret != 8'hff))
              else $display("FAIL ImplyNow_A @%0t", $time);

  // 3. Next-cycle |=> implication (tests armed=1 across cycles)
  ImplyNext_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                req_i |=> gnt_i)
               else $display("FAIL ImplyNext_A @%0t", $time);

  // 4. Multi-cycle ##1 / ##2 delay chain
  Delay2_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                             req_i |-> ##1 req_d1_q ##1 (stage2_q != 8'h00))
            else $display("FAIL Delay2_A @%0t", $time);

  // 5. cover property WITH pass action block
  CovHit_C: cover property (@(posedge clk_i) disable iff (!rst_ni)
                            req_i && gnt_i)
            $display("PASS CovHit_C @%0t", $time);

  // 6. cover property WITHOUT pass action block
  CovSilent_C: cover property (@(posedge clk_i) disable iff (!rst_ni)
                               req_d1_q && (stage1_q == 8'h33));
endmodule

module svsim_sva_fast1;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic       req_i  = 1'b0;
  logic       gnt_i  = 1'b0;
  logic [7:0] din_i  = 8'h11;
  wire  [7:0] dout_o;

  svsim_sva_fast1_dut dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // Quiet cycles (req=0, known values) -> exercises fast-exit skips
    repeat (3) @(negedge clk_i);

    // Passing req -> next cycle gnt=1, stage2 non-zero
    din_i = 8'h33;
    req_i = 1'b1;
    gnt_i = 1'b1;   // Hits CovHit_C
    @(negedge clk_i);
    req_i = 1'b0;
    din_i = 8'h22;
    @(negedge clk_i);

    // Trigger ImplyNow_A fail: stage1_q = 8'ha5 => comb_secret = 8'hff
    din_i = 8'ha5;
    @(negedge clk_i);
    req_i = 1'b1;
    gnt_i = 1'b0;   // Also causes ImplyNext_A fail on next edge
    @(negedge clk_i);
    req_i = 1'b0;
    @(negedge clk_i);

    // Trigger KnownStage1_A fail with X on din_i -> stage1_q
    din_i = 8'hXX;
    @(negedge clk_i);
    din_i = 8'h42;
    @(negedge clk_i);

    // Trigger Delay2_A fail (stage2_q becomes 8'h00 two cycles after req)
    din_i = 8'h00;
    @(negedge clk_i);
    req_i = 1'b1;
    gnt_i = 1'b1;
    @(negedge clk_i);
    req_i = 1'b0;
    @(negedge clk_i);
    @(negedge clk_i);

    $display("DONE dout=%h", dout_o);
    $finish;
  end
endmodule
