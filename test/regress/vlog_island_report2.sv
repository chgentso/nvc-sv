// Clocked simple immediate assertions and assumptions (passing and failing,
// default fail action, custom fail action, pass action, async reset).

module rep2_dut (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       en,
  input  logic [3:0] a,
  output logic [3:0] q
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) q <= 4'h0;
    else if (en) q <= a;
  end

  // Simple immediate assert with else $error
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) ;
    else if (en)
      assert (a < 4'd10) else $error("A_RANGE a=%0d", a);
  end

  // Simple immediate assert with default fail action (no action block)
  always_ff @(negedge clk) begin
    if (rst_n && en)
      assert (a !== 4'h0);
  end

  // Simple immediate assert with pass and fail actions
  always_ff @(posedge clk) begin
    if (rst_n && en)
      assert (a[0] == 1'b0) $info("EVEN a=%0d", a);
      else $warning("ODD a=%0d", a);
  end

  // Simple immediate assume
  always_ff @(posedge clk) begin
    if (rst_n && en)
      assume (a < 4'd15) else $warning("ASSUME_MAX a=%0d", a);
  end
endmodule

module vlog_island_report2;
  logic       clk = 0;
  logic       rst_n = 0;
  logic       en = 0;
  logic [3:0] a = 4'h0;
  wire  [3:0] q;

  rep2_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    @(posedge clk); en = 1; a = 4'd2;
    @(posedge clk); a = 4'd3;
    @(posedge clk); a = 4'd12;
    @(posedge clk); a = 4'd15;
    @(posedge clk); a = 4'd0;
    @(posedge clk); en = 0; a = 4'd15;
    @(posedge clk); #1;
    $display("DONE q=%0d", q);
    $finish;
  end
endmodule
