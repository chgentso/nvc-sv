// Verify M6a feature 3: combinational R-cones (always_comb and always @(sig)
// immediate assertions & reports), unpublished read-net value sync, create_seq
// wakeup ordering, unrelated-signal non-refire, dead comb report retirement,
// and NVC_CHECKER_VERIFY=1 glitch tolerance.

module dut_comb_rep (
  input  logic       a,
  input  logic       b,
  input  logic [1:0] bus,
  input  logic       other_in,
  output logic       other_out
);
  // Unpublished internal wire read by combinational R-cones
  logic inv_a;
  assign inv_a = ~a;
  assign other_out = ~other_in;

  // Settled invariant: transient delta glitch between a and inv_a must NOT
  // cause NVC_CHECKER_VERIFY=1 false alarm.
  always_comb begin
    assert (a === ~inv_a) else $display("FAIL GlitchInvariant_A @%0t", $time);
  end

  // Two always_comb reports that must fire in create_seq order and see
  // value-synced unpublished inv_a
  always_comb begin
    if (b === 1'b1)
      assert (inv_a === 1'b0)
        else $display("FAIL CombFirst_A @%0t inv_a=%b", $time, inv_a);
  end

  always_comb begin
    if (b === 1'b1)
      assert (inv_a === 1'b0)
        else $display("FAIL CombSecond_A @%0t inv_a=%b", $time, inv_a);
  end

  // Level-sensitive always @(bus) matching OpenTitan ASSERT_I pattern
  always @(bus) begin
    assert (!(bus[0] === 1'b1 && bus[1] === 1'b0))
      else $display("FAIL LevelBus_A @%0t bus=%b", $time, bus);
  end

  // Dead combinational report (constant-false guard)
  always_comb begin
    if (1'b0)
      $display("DEAD CombDead @%0t", $time);
  end
endmodule

module vlog_sva_m6_3;
  logic       a = 1'b1;
  logic       b = 1'b0;
  logic [1:0] bus = 2'b00;
  logic       other_in = 1'b0;
  logic       other_out;

  dut_comb_rep u_dut (
    .a(a), .b(b), .bus(bus), .other_in(other_in), .other_out(other_out)
  );

  initial begin
    // 1) Toggle unrelated signal: no comb report should fire
    #10 other_in = 1'b1;
    #10 other_in = 1'b0;

    // 2) a=0, b=1 -> inv_a=1 -> CombFirst_A then CombSecond_A fire once
    #10 a = 1'b0; b = 1'b1;

    // 3) Toggle unrelated signal while b=1, a=0: CombFirst/Second must NOT re-fire!
    #10 other_in = 1'b1;
    #10 other_in = 1'b0;

    // 4) Clear b=0, then violate LevelBus_A (bus = 2'b01)
    #10 b = 1'b0;
    #10 bus = 2'b01;

    // 5) Toggle unrelated signal while bus=2'b01: LevelBus_A must NOT re-fire!
    #10 other_in = 1'b1;

    // 6) Recover bus=2'b11, toggle a=1 (exercises GlitchInvariant_A)
    #10 bus = 2'b11; a = 1'b1;
    #10 a = 1'b0;
    #10 a = 1'b1;

    #10 $display("DONE");
    $finish;
  end
endmodule
