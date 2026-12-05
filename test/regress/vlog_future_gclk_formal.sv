// IEEE 1800-2017 16.9.4: a boolean expression with a future global
// clocking function is evaluated at the next tick of the global clock, so
// the other values in it are those of the previous tick.  This holds for
// a formal argument of a property as for a module variable (16.12.19).
module vlog_future_gclk_formal;
  bit clk = 0;
  int cyc = 0;
  int fails = 0, passes = 0;

  global clocking @(posedge clk); endclocking

  always #5 clk = ~clk;
  always @(posedge clk) cyc <= cyc + 1;

  property same(sig);
    @(posedge clk) ($future_gclk(sig) == $future_gclk(cyc))
      && ($changed(sig) == $changed(cyc)) && ($past(sig) == $past(cyc))
      && ($rising_gclk(sig) == $rising_gclk(cyc));
  endproperty

  assert property (same(cyc)) passes++; else fails++;

  initial begin
    #102;
    if (fails == 0 && passes > 5) $display("PASSED");
    else $display("FAILED %0d %0d", passes, fails);
    $finish;
  end
endmodule
