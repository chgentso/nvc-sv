// Regression test for breaking an RT_ISIG_DIRECT_LINK whose source carries
// RT_ISIG_RESET_LATE while mgr->late_pending is still set at time zero (for
// example when waveform dumping attaches an observer to the connecting net).
// Under --2state=all, the child's combinational output evaluates to 2'b11
// during pre-time-zero reset evaluation (unpublished because of
// RT_ISIG_RESET_LATE, so the kernel net stays 2'b00), then settles to 2'b00
// at time-zero delta 0.  Breaking the direct link must keep the reader island
// in sync with the kernel net (2'b00), not copy the unpublished 2'b11 value.
module v2t0dl_child (
  input  logic              clk,
  input  logic [3:0]        sel,
  output logic signed [1:0] out,
  output logic [3:0]        q_out
);
  logic [3:0] s;

  always @* begin : c_comb
    s = sel;
  end

  assign out = (s == 4'd0) ? 2'sb11 : 2'sb00;

  always_ff @(posedge clk) begin
    q_out <= s;
  end
endmodule

module v2t0dl_parent (
  input  logic       clk,
  input  logic [3:0] din,
  input  logic [3:0] sel,
  output logic [3:0] y,
  output logic [3:0] q_p,
  output logic [3:0] q_c
);
  logic signed [1:0] mid;

  v2t0dl_child u_child (
    .clk(clk),
    .sel(sel),
    .out(mid),
    .q_out(q_c)
  );

  always_comb begin : p_comb
    y = mid ? (din + 4'd2) : 4'd0;
  end

  always_ff @(posedge clk) begin
    q_p <= y;
  end
endmodule

module vlog_2state_t0_direct_late1;
  logic       clk;
  logic [3:0] din;
  logic [3:0] sel;
  wire  [3:0] y, q_p, q_c;

  v2t0dl_parent u_parent (
    .clk(clk),
    .din(din),
    .sel(sel),
    .y(y),
    .q_p(q_p),
    .q_c(q_c)
  );

  initial begin
    clk = 1'b0;
    sel = 4'd1;
    din = 4'd3;
    #2;
    if (y !== 4'd0) begin
      $display("FAIL t=2 y=%0d (expected 0)", y);
      $finish;
    end
    din = 4'd5;
    #2;
    if (y !== 4'd0) begin
      $display("FAIL t=4 y=%0d (expected 0)", y);
      $finish;
    end
    clk = 1'b1;
    #2;
    $display("FINAL y=%b q_p=%b q_c=%b", y, q_p, q_c);
    if (y !== 4'd0 || q_p !== 4'd0 || q_c !== 4'd1) begin
      $display("FAIL final mismatch");
      $finish;
    end
    $display("PASS");
    $finish;
  end
endmodule
