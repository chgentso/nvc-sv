// IEEE 1800-2017 16.13 multi-clock sequences and properties:
// ##1, ##0, |->, |=>, #-#, #=#, property and/or, if/else, same-clock throughout,
// and disable iff.
module svamulticlk1;
  logic c1 = 0, c2 = 0, c3 = 0;
  logic a = 0, b = 0, d = 0, rst = 0;
  logic sim_c1 = 0, sim_c2 = 0, sim_a = 0, sim_b = 0;
  int pass_impl_non = 0, pass_impl_over = 0, pass_dly1 = 0, pass_dly0 = 0;
  int pass_sim0 = 0, pass_and = 0, pass_or = 0, pass_if = 0, pass_thru = 0;
  int errs = 0;

  always #5 c1 = ~c1;
  always #7 c2 = ~c2;
  always #11 c3 = ~c3;

  // Simultaneous edges on sim_c1 and sim_c2 every 10 time units
  always #5 begin
    sim_c1 = ~sim_c1;
    sim_c2 = ~sim_c2;
  end

  // Basic non-overlapping implication across different clocks
  assert property (@(posedge c1) a |=> @(posedge c2) b)
    pass_impl_non++;
    else errs++;

  // Overlapping implication across different clocks
  assert property (@(posedge c1) a |-> @(posedge c2) b)
    pass_impl_over++;
    else errs++;

  // Multi-clock sequence concatenation ##1 and ##0
  assert property (@(posedge c1) a |-> (@(posedge c1) a ##1 @(posedge c2) b))
    pass_dly1++;
    else errs++;

  assert property (@(posedge sim_c1) sim_a ##0 @(posedge sim_c2) sim_b)
    pass_sim0++;
    else errs++;

  // Simultaneous ##0 vs ##1: sim_a and sim_b both hold at t=5, sim_b stays 1
  assert property (@(posedge sim_c1) sim_a |-> @(posedge sim_c2) sim_b)
    pass_dly0++;
    else errs++;

  // Property and / or across different clocks
  assert property ((@(posedge c1) a) and (@(posedge c2) b))
    pass_and++;
    else errs++;

  assert property ((@(posedge c1) a) or (@(posedge c3) d))
    pass_or++;
    else errs++;

  // Multi-clock if/else
  assert property (@(posedge c1) if (a) @(posedge c2) b else @(posedge c3) d)
    pass_if++;
    else errs++;

  // Same-clock redundant clocking inside throughout (16.7 style)
  sequence same_clk_seq;
    @(posedge c1) (a ##1 a) intersect (a ##[1:2] a);
  endsequence
  assert property (@(posedge c1) a throughout same_clk_seq)
    pass_thru++;
    else errs++;

  // disable iff aborts pending multi-clock attempt
  assert property (@(posedge c1) disable iff (rst) a |=> @(posedge c2) !b)
    else begin
      if (!rst) errs++;
    end

  initial begin
    a = 1; b = 1; d = 1;
    sim_a = 1; sim_b = 1;
    rst = 1;
    #3 rst = 0;
    #4 rst = 1; // keep !b property disabled while b == 1
    #80;
    if (errs == 0 && pass_impl_non > 0 && pass_impl_over > 0
        && pass_dly1 > 0 && pass_sim0 > 0 && pass_and > 0
        && pass_or > 0 && pass_if > 0 && pass_thru > 0)
      $display("PASSED");
    else
      $display("FAILED errs=%0d non=%0d over=%0d d1=%0d s0=%0d and=%0d or=%0d if=%0d thru=%0d",
               errs, pass_impl_non, pass_impl_over, pass_dly1, pass_sim0,
               pass_and, pass_or, pass_if, pass_thru);
    $finish;
  end
endmodule
