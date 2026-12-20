// Under --2state=all (--2state-time0 on), an always @* block running in the
// kernel at time-zero delta 0 writes its outputs with blocking assignments
// before a reset-triggered always_ff @(negedge clk) in an RTL island samples
// them (directly or through a continuous assign in the island).  The island
// must observe the same time-zero value as --rtl-islands=off.
module v2t0_sub (
  input  logic       clk,
  output logic [5:0] direct_q,
  output logic [5:0] comb_q,
  output logic [5:0] comb_s,
  output logic [5:0] wire_s
);
  logic [5:0] k_direct;
  logic [5:0] k_comb;
  logic [1:0] dummy;

  // Kept outside the island by $display; drives an FF input directly
  always @* begin : p_direct
    k_direct = 6'b101101;
    $display("DIRECT %b", k_direct);
  end

  // Kept outside the island by $display; feeds an island continuous assign
  always @* begin : p_comb
    k_comb = 6'b011010;
    $display("COMB %b", k_comb);
  end

  assign comb_s = k_comb;
  assign wire_s = ~k_comb;

  always_ff @(negedge clk) begin
    direct_q <= k_direct;
    comb_q   <= comb_s;
  end
endmodule

module vlog_2state_t0_island_dep1;
  logic       clk;
  wire  [5:0] direct_q, comb_q, comb_s, wire_s;

  v2t0_sub u (
    .clk(clk),
    .direct_q(direct_q),
    .comb_q(comb_q),
    .comb_s(comb_s),
    .wire_s(wire_s)
  );

  initial begin
    #1;
    $display("Q direct=%b comb=%b comb_s=%b wire_s=%b",
             direct_q, comb_q, comb_s, wire_s);
    $finish;
  end
endmodule
