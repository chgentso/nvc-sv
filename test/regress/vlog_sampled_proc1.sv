// IEEE 1800-2017 16.9.3 and 16.5.1: $sampled may be used in procedural
// code and gives the value of its argument in the Preponed region, before
// the blocking and nonblocking assignments of the time step.
module vlog_sampled_proc1;
  bit clk = 0;
  reg [3:0] a = 0, b = 0;
  int errors = 0, ticks = 0;

  always #5 clk = ~clk;

  always @(posedge clk) begin
    a <= a + 1;
    b = b + 1;
    ticks++;
    if ($sampled(a) !== $sampled(b) || $sampled(a) !== a) begin
      $display("%0t: $sampled(a) = %0d, $sampled(b) = %0d", $time,
               $sampled(a), $sampled(b));
      errors++;
    end
    if ($sampled(b) !== b - 4'd1 || $sampled({a, b}) !== {a, a}) begin
      $display("%0t: $sampled(b) = %0d, b = %0d", $time, $sampled(b), b);
      errors++;
    end
    if ($sampled(clk) !== 1'b0) begin
      $display("%0t: $sampled(clk) = %b", $time, $sampled(clk));
      errors++;
    end
  end

  initial begin
    #100;
    if (errors == 0 && ticks == 10) $display("PASSED");
    else $display("FAILED");
    $finish;
  end
endmodule
