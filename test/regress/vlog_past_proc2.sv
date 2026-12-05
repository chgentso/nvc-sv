// IEEE 1800-2017 16.9.3: sampled value functions in an always procedure
// use its event control as the clocking event.  $past with a number of
// ticks and a gating expression, and the default sampled value of the
// expression before the first tick (16.5.1).
module vlog_past_proc2;
  bit clk = 0;
  bit f = 1;                  // Default sampled value is 1
  bit [3:0] c = 0;
  int errors = 0, ticks = 0;

  initial f = 0;
  always #5 clk = ~clk;

  task check(string what, int got, int exp);
    if (got !== exp) begin
      $display("tick %0d: %s got %0d expected %0d", ticks, what, got, exp);
      errors++;
    end
  endtask

  // The n-th odd tick strictly before tick t or the default value 0
  function automatic int gated(int t, int n);
    int v = (t % 2 == 0) ? t - 1 : t - 2;
    v -= 2 * (n - 1);
    return v < 0 ? 0 : v;
  endfunction

  always @(posedge clk) begin
    ticks <= ticks + 1;
    c <= c + 1;
    // c is equal to ticks at each tick
    check("$fell", $fell(f), ticks == 0);
    check("$past(c, 2)", $past(c, 2), ticks < 2 ? 0 : ticks - 2);
    check("$past(c, 3)", $past(c, 3), ticks < 3 ? 0 : ticks - 3);
    // Gated by c[0]: ticks 1, 3, 5, ...
    check("$past(c, 1, c[0])", $past(c, 1, c[0]), gated(ticks, 1));
    check("$past(c, 2, c[0])", $past(c, 2, c[0]), gated(ticks, 2));
    check("$stable(c[3])", $stable(c[3]), ticks != 8);
    check("$changed(c[3])", $changed(c[3]), ticks == 8);
    check("$rose(c[1])", $rose(c[1]), ticks % 4 == 2);
  end

  initial begin
    #102;
    if (ticks != 10) errors++;
    if (errors == 0) $display("PASSED");
    else $display("FAILED");
    $finish;
  end
endmodule
