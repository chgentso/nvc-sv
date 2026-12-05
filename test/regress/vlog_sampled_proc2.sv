// IEEE 1800-2017 16.5.1, 16.9.3: $sampled in always_comb, always_latch and
// always @* gives the value in the Preponed region.  The implicit
// sensitivity list (9.2.2.2.1) has the variable read by the argument.
module vlog_sampled_proc2;
  bit clk;
  reg [3:0] v = 0, w = 0;
  int errors = 0;
  bit seen [10];
  logic [3:0] arr [2];

  always #5 clk = ~clk;

  always @(posedge clk) begin
    v <= v + 1;
    w = w + 1;
    arr[1] = w;
  end

  // clk rises at 5, 15, ...: it is sampled low in those time steps
  always_comb
    if ($time % 10 == 5) begin
      seen[$time / 10] = 1;
      if ($sampled(clk) !== 1'b0) begin
        $display("%0t: always_comb $sampled(clk) = %b", $time, $sampled(clk));
        errors++;
      end
    end

  always @*
    if ($time % 10 == 5 && $sampled(w) !== w - 4'd1) begin
      $display("%0t: always @* $sampled(w) = %0d w = %0d", $time,
               $sampled(w), w);
      errors++;
    end

  always_latch
    if (clk && $time > 0 && $sampled(arr[1]) === arr[1]) begin
      $display("%0t: always_latch $sampled(arr[1]) = %0d", $time,
               $sampled(arr[1]));
      errors++;
    end

  initial begin
    #100;
    foreach (seen[i])
      if (!seen[i]) begin
        $display("always_comb did not run at %0d", i * 10 + 5);
        errors++;
      end
    if (errors == 0) $display("PASSED");
    else $display("FAILED");
    $finish;
  end
endmodule
