module svsim_sva_m6_2_dut #(
  parameter int N_SMALL = 4,
  parameter int N_WIDE  = 16
) (
  input  logic               clk_i,
  input  logic               rst_ni,
  input  logic [N_SMALL-1:0] req_i,
  input  logic [N_SMALL-1:0] gnt_i,
  input  logic [N_SMALL-1:0] dis_i,
  input  logic [N_WIDE-1:0]  vld_i,
  input  logic [N_WIDE-1:0]  rdy_i,
  output logic [N_SMALL-1:0] seen_o
);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni)
      seen_o <= '0;
    else
      seen_o <= seen_o | (req_i & gnt_i);
  end

  // Unshared / small for-generate: per-lane generate-local FF + parent slice +
  // per-lane async disable iff + $rose history
  for (genvar i = 0; i < N_SMALL; i++) begin : gen_lane
    logic armed_q;

    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni)
        armed_q <= 1'b0;
      else
        armed_q <= req_i[i];
    end

    LaneGnt_A: assert property (@(posedge clk_i) disable iff (!rst_ni || dis_i[i])
                                req_i[i] |=> gnt_i[i])
               else $display("FAIL LaneGnt_A[%0d] @%0t", i, $time);

    LaneRose_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                 $rose(armed_q) |-> gnt_i[i])
                else $display("FAIL LaneRose_A[%0d] @%0t", i, $time);
  end

  // Wider for-generate (exercises shared VLOG_F_GEN_SHARED lowering when
  // enabled, verifying per-instance (scope_ctx, proc_id) isolation)
  for (genvar k = 0; k < N_WIDE; k++) begin : gen_wide
    WideAck_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                vld_i[k] |-> rdy_i[k])
               else $display("FAIL WideAck_A[%0d] @%0t", k, $time);
  end
endmodule

module svsim_sva_m6_2;
  logic        clk_i  = 1'b0;
  logic        rst_ni = 1'b0;
  logic [3:0]  req_i  = 4'b0;
  logic [3:0]  gnt_i  = 4'b0;
  logic [3:0]  dis_i  = 4'b0;
  logic [15:0] vld_i  = 16'h0;
  logic [15:0] rdy_i  = 16'h0;
  logic [3:0]  seen_o;

  svsim_sva_m6_2_dut u_dut (
    .clk_i, .rst_ni, .req_i, .gnt_i, .dis_i, .vld_i, .rdy_i, .seen_o
  );

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // Clean idle cycles (allows all 24 generate C-cones to park)
    repeat (5) @(negedge clk_i);

    // Lane 0 succeeds; Lane 2 fails LaneGnt_A & LaneRose_A
    req_i = 4'b0101;
    gnt_i = 4'b0001;
    @(negedge clk_i);
    req_i = 4'b0000;
    gnt_i = 4'b0001;
    @(negedge clk_i);

    // Lanes 1 and 3 both request; asynchronously disable ONLY lane 1 between edges
    req_i = 4'b1010;
    gnt_i = 4'b0000;
    @(posedge clk_i);
    #2 dis_i = 4'b0010;
    #2 dis_i = 4'b0000;
    @(negedge clk_i);
    req_i = 4'b0000;
    gnt_i = 4'b0000;
    @(negedge clk_i);

    // Trigger distinct wide lanes (k=0, k=7, k=15) without cross-lane collision
    vld_i = 16'h8081;
    rdy_i = 16'h0080; // k=7 ok, k=0 and k=15 fail
    @(negedge clk_i);
    vld_i = 16'h0000;
    rdy_i = 16'h0000;
    repeat (3) @(negedge clk_i);

    $display("DONE seen=%b", seen_o);
    $finish;
  end
endmodule
