// IEEE 1800-2017 16.9.3: the clocking event argument of a sampled value
// function may differ from the clock of its context.  The past value is
// the sampled value at the strictly prior tick of that event, also when
// the two clocks tick in the same time step, in an assertion, in an
// always procedure and through the global clock functions (16.9.4).
module vlog_sampled_clock1;
  bit clk = 0, fclk = 0, sclk = 0;
  bit [7:0] c = 0;            // Changes at each fclk tick
  bit [3:0] s = 0;            // Changes at each sclk tick
  int errors = 0, aok = 0, gok = 0;

  global clocking @(posedge fclk); endclocking

  always #5 clk = ~clk;       // posedge at 5, 15, 25, ...
  always #2 fclk = ~fclk;     // posedge at 2, 6, 10, ...
  always #5 sclk = ~sclk;     // Same time steps as clk

  always @(posedge fclk) c <= c + 1;
  always @(posedge sclk) s <= s + 1;

  // The fclk tick before clk at time t is t-1 or t-3 and c counts them
  function automatic int cfast(int t);
    return (t - 2) / 4;       // Value sampled at the last tick before t
  endfunction

  always @(posedge clk) begin
    automatic int t = $time;
    if ($past(c, 1, , @(posedge fclk)) !== cfast(t)) begin
      $display("%0d: past(c) %0d", t, $past(c, 1, , @(posedge fclk)));
      errors++;
    end
    if ($past(c, 2, , @(posedge fclk)) !== (t < 7 ? 0 : cfast(t) - 1)) begin
      $display("%0d: past(c, 2) %0d", t, $past(c, 2, , @(posedge fclk)));
      errors++;
    end
    // sclk ticks in this time step too: the strictly prior tick
    if ($past(s, 1, , @(posedge sclk)) !== (t < 15 ? 0 : s - 1)) begin
      $display("%0d: past(s) %0d", t, $past(s, 1, , @(posedge sclk)));
      errors++;
    end
    if ($rose(c[0], @(posedge fclk)) !== (cfast(t) % 2 == 0)) begin
      $display("%0d: rose", t);
      errors++;
    end
    if ($past_gclk(c) !== cfast(t)) begin
      $display("%0d: past_gclk(c) %0d", t, $past_gclk(c));
      errors++;
    end
    if ($stable(c, @(posedge fclk)) !== 0) begin
      $display("%0d: stable", t);
      errors++;
    end
  end

  assert property (@(posedge clk) $past(c, 1, , @(posedge fclk)) == c - 1)
    aok++;
  else begin
    $display("%0d: assertion failed", $time);
    errors++;
  end

  assert property (@(posedge clk) $changed_gclk(c) && $past(s, 1, , @(posedge sclk)) == s - 1)
    gok++;
  else if ($time > 5) begin
    $display("%0d: gclk assertion failed", $time);
    errors++;
  end

  initial begin
    #101;
    if (aok != 10 || gok != 9) begin
      $display("aok=%0d gok=%0d", aok, gok);
      errors++;
    end
    if (errors == 0) $display("PASSED");
    else $display("FAILED");
    $finish;
  end
endmodule
