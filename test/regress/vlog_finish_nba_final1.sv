module vlog_finish_nba_final1;
  logic clk = 0;
  logic [7:0] q = 8'h11;
  logic [7:0] d = 8'h5A;

  always #5 clk = ~clk;

  always_ff @(posedge clk) begin
    q <= d;
    if (d == 8'h5A) begin
      $finish;
    end
  end

  final begin
    if (q !== 8'h5A) begin
      $display("FAIL: final saw stale q=%02h expected 5a", q);
      $fatal(1);
    end
    $display("PASSED");
  end
endmodule
