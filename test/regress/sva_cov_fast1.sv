module sva_cov_fast1_dut #(
  parameter int NL = 2
) (
  input  logic          clk_i,
  input  logic          rst_ni,
  input  logic          req_i,
  input  logic          ack_i,
  input  logic          en_i,
  input  logic [7:0]    val_i,
  input  logic [NL-1:0] l_req,
  input  logic [NL-1:0] l_gnt,
  output logic          q_o,
  output logic [7:0]    comb_sum_o
);
  // Pure FF + immediate assertions (must stay exact under --cover=assertion,functional)
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      q_o <= 1'b0;
    end else begin
      q_o <= req_i & ack_i;
      FfImmAssert_A: assert (!en_i || val_i != 8'hff)
                     else $display("IMM_FF_FAIL @%0t", $time);
      FfImmCov_C:    cover (req_i && ack_i);
    end
  end

  // Combinational block with immediate assume + cover
  always_comb begin
    comb_sum_o = val_i + 8'd1;
    if (rst_ni && en_i) begin
      CombImmAssume_M: assume (val_i < 8'hf0);
      CombImmCov_C:    cover (val_i == 8'h2a);
    end
  end

  // Standalone $display + unique case R-cone (must remain absorbed as IPROC_REPORT!)
  always_ff @(posedge clk_i) begin
    if (rst_ni && req_i && !ack_i)
      $display("REPORT_REQ_NO_ACK @%0t", $time);
    unique case ({req_i, ack_i})
      2'b00, 2'b01, 2'b10, 2'b11: ;
    endcase
  end

  // Concurrent C-cones: parked idle cycles + vacuous vs pass vs fail vs disable iff
  DutReqAck_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                req_i |=> ack_i)
               else $display("FAIL DutReqAck_A @%0t", $time);

  DutKnown_M:  assume property (@(posedge clk_i) disable iff (!rst_ni)
                                en_i |-> !$isunknown(val_i));

  DutHit_C:    cover property (@(posedge clk_i) disable iff (!rst_ni)
                               req_i && ack_i);

  for (genvar i = 0; i < NL; i++) begin : gen_lane
    LaneGnt_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                l_req[i] |-> l_gnt[i]);
  end
endmodule

module sva_cov_fast1;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic       req_i  = 1'b0;
  logic       ack_i  = 1'b0;
  logic       en_i   = 1'b0;
  logic [7:0] val_i  = 8'h00;
  logic [1:0] l_req  = 2'b00;
  logic [1:0] l_gnt  = 2'b00;
  logic       q_o;
  logic [7:0] comb_sum_o;

  sva_cov_fast1_dut u_dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    // Cycles in reset (disabled)
    repeat (2) @(negedge clk_i);
    rst_ni = 1'b1;

    // 8 idle cycles so all concurrent C-cones park and accumulate O(1) ticks
    repeat (8) @(negedge clk_i);

    // Trigger comb immediate cover + pass concurrent assume
    en_i  = 1'b1;
    val_i = 8'h2a;
    req_i = 1'b1;
    l_req = 2'b01;
    l_gnt = 2'b01;
    @(negedge clk_i);

    // Ack arrives + hit immediate & concurrent cover; lane 1 fails
    ack_i = 1'b1;
    l_req = 2'b10;
    l_gnt = 2'b00;
    @(negedge clk_i);

    // Trigger immediate assert + immediate assume failure on FF and comb
    req_i = 1'b0;
    ack_i = 1'b0;
    l_req = 2'b00;
    val_i = 8'hff;
    @(negedge clk_i);

    // More idle cycles -> C-cones re-park and flush at simulation end
    en_i  = 1'b0;
    val_i = 8'h00;
    repeat (6) @(negedge clk_i);

    $display("DONE q=%b sum=%h", q_o, comb_sum_o);
    $finish;
  end
endmodule
