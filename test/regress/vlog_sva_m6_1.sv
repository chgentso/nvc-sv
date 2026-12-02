// Verify M6a: multi-signal & multi-bit disable_in_engine, async disable
// pulse between clock edges, simultaneous NBA non-glitch, and generate-block
// SVA helper retirement (including untaken if-generate dead orphans).

module dut_dis #(
  parameter bit EN_GEN = 1,
  parameter bit EN_DEAD = 0
) (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       en,
  input  logic       abort,
  input  logic [1:0] mode,
  input  logic       req,
  input  logic       ack,
  input  logic       data,
  input  logic       sel_a,
  input  logic       sel_b
);
  logic q_a, q_b;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      q_a <= 1'b1;
      q_b <= 1'b0;
    end else begin
      q_a <= sel_a;
      q_b <= sel_b;
    end
  end

  // Multi-signal 1-bit disable iff
  MultiSig_A: assert property (@(posedge clk) disable iff (!rst_n || !en)
      data == 1'b1)
    else $display("FAIL MultiSig_A @%0t", $time);

  // Multi-bit comparison in disable iff
  MultiBit_A: assert property (@(posedge clk) disable iff (!rst_n || mode == 2'd3)
      data == 1'b1)
    else $display("FAIL MultiBit_A @%0t", $time);

  // Temporal property with async abort between clock edges
  SeqDis_A: assert property (@(posedge clk) disable iff (!rst_n || abort)
      req |=> ack)
    else $display("FAIL SeqDis_A @%0t", $time);

  // Simultaneous NBA update on q_a/q_b: q_a=1,q_b=0 -> q_a=0,q_b=1 must NOT
  // falsely trigger (q_a && q_b) disable.
  NoGlitch_A: assert property (@(posedge clk) disable iff (!rst_n || (q_a && q_b))
      req |=> ack)
    else $display("FAIL NoGlitch_A @%0t", $time);

  // Taken if-generate with assertion
  if (EN_GEN) begin : gen_assert
    GenAssert_A: assert property (@(posedge clk) disable iff (!rst_n || !en)
        data == 1'b1)
      else $display("FAIL GenAssert_A @%0t", $time);
  end

  // Untaken if-generate whose synthetic SVA helper becomes a dead orphan
  if (EN_DEAD) begin : gen_dead
    DeadAssert_A: assert property (@(posedge clk) disable iff (!rst_n)
        ack == 1'b0)
      else $display("FAIL DeadAssert_A @%0t", $time);
  end
endmodule

module vlog_sva_m6_1;
  logic       clk = 0;
  logic       rst_n = 0;
  logic       en = 0;
  logic       abort = 0;
  logic [1:0] mode = 2'd0;
  logic       req = 0;
  logic       ack = 0;
  logic       data = 1'b1;
  logic       sel_a = 1'b1;
  logic       sel_b = 1'b0;

  always #5 clk = ~clk;

  dut_dis #(.EN_GEN(1), .EN_DEAD(0)) u_dut (
    .clk(clk), .rst_n(rst_n), .en(en), .abort(abort), .mode(mode),
    .req(req), .ack(ack), .data(data), .sel_a(sel_a), .sel_b(sel_b)
  );

  initial begin
    // Release reset
    @(negedge clk);
    rst_n = 1'b1;
    en = 1'b1;

    // 1) data=0 with en=0 and mode=3: MultiSig_A, GenAssert_A, MultiBit_A disabled
    @(negedge clk);
    en = 1'b0; mode = 2'd3; data = 1'b0;
    @(posedge clk);

    // 2) data=0 with en=1, mode=2: all three fire
    @(negedge clk);
    en = 1'b1; mode = 2'd2; data = 1'b0;
    @(posedge clk);

    // 3) Restore data=1; issue req=1 then pulse abort between clock edges
    @(negedge clk);
    data = 1'b1; req = 1'b1; ack = 1'b0;
    @(posedge clk);
    #2 abort = 1'b1;
    #2 abort = 1'b0;
    req = 1'b0;
    // Next posedge: SeqDis_A was cancelled by async abort pulse; NoGlitch_A fails!
    @(posedge clk);

    // 4) Simultaneous NBA swap q_a(1->0), q_b(0->1) while req|=>ack is armed:
    //    must NOT glitch disable NoGlitch_A, so both SeqDis_A and NoGlitch_A fail!
    @(negedge clk);
    req = 1'b1; ack = 1'b0; sel_a = 1'b0; sel_b = 1'b1;
    @(posedge clk);
    @(negedge clk);
    req = 1'b0;
    @(posedge clk);

    // 5) Genuine q_a=1 && q_b=1 disables NoGlitch_A
    @(negedge clk);
    req = 1'b1; ack = 1'b0; sel_a = 1'b1; sel_b = 1'b1;
    @(posedge clk);
    @(negedge clk);
    req = 1'b0;
    @(posedge clk);

    @(negedge clk);
    $display("DONE");
    $finish;
  end
endmodule
