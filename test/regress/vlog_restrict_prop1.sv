// Test concurrent and procedural restrict property (IEEE 1800-2017 16.14.4).
// Restrict properties are formal constraints and ignored in simulation.
module vlog_restrict_prop1;
  logic clk = 0;
  int   cnt = 0;

  always #5 clk = ~clk;

  always @(posedge clk) begin
    cnt <= cnt + 1;
    restrict property (cnt == 999);
    if (cnt == 4) begin
      $display("PASSED");
      $finish;
    end
  end

  restrict property (@(posedge clk) cnt == 0);
  r_lbl: restrict property (@(posedge clk) cnt == 123);

  assert property (@(posedge clk) cnt < 10);
  assume property (@(posedge clk) cnt < 10);
endmodule
