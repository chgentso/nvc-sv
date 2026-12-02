// Clocked report processes (R-cones): $display/$error behind conditions,
// constant-false guard, concurrent assertion split (sva_helper / sva_kernel),
// and mixed state+display staying syscall.

module rep1_dut #(
  parameter bit VERBOSE_P = 1'b0
) (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       en,
  input  logic [7:0] data,
  output logic [7:0] q,
  output logic [7:0] q_mix
);
  // Pure FF process
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) q <= 8'h00;
    else if (en) q <= data;
  end

  // Eligible R-cone: clocked $display with $time and %m
  always_ff @(negedge clk) begin
    if (rst_n && en && data[7])
      $display("%m: @%0t high_bit data=%h q=%h", $time, data, q);
  end

  // Eligible R-cone with constant-false guard (report_dead)
  always_ff @(posedge clk) begin
    if (VERBOSE_P && en)
      $display("NEVER_PRINTED data=%h", data);
  end

  // Non-report: writes module state + $display -> stays syscall
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) q_mix <= 8'h00;
    else begin
      q_mix <= data ^ 8'h5a;
      if (en && data == 8'hff)
        $display("MIXED_WRITE data=%h", data);
    end
  end

  // Concurrent assertion: sva_helper + sva_kernel
  assert property (@(posedge clk) disable iff (!rst_n)
                   en |-> (data !== 8'hxx));
endmodule

module vlog_island_report1;
  logic       clk = 0;
  logic       rst_n = 0;
  logic       en = 0;
  logic [7:0] data = 8'h00;
  wire  [7:0] q, q_mix;

  rep1_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    @(posedge clk); en = 1; data = 8'h12;
    @(posedge clk); data = 8'h85;
    @(posedge clk); data = 8'hff;
    @(posedge clk); en = 0; data = 8'h99;
    @(posedge clk); en = 1; data = 8'h80;
    @(posedge clk); #1;
    $display("DONE q=%h q_mix=%h", q, q_mix);
    $finish;
  end
endmodule
