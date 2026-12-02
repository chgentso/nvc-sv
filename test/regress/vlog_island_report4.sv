// Unpublished internal signals printed in $display, immediate assert on X/Z
// and speculative 2-state deopt, create_seq ordering of multiple report procs
// in one domain, dead report guard, and VCD wave observer attach.

module rep4_dut #(parameter VERBOSE = 0) (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       en,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  // Purely internal registers/wires: unpublished except on report hit or wave
  logic [7:0] hidden_reg;
  logic [7:0] hidden_comb;

  always_comb hidden_comb = hidden_reg ^ 8'h5a;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      hidden_reg <= 8'h00;
      dout       <= 8'h00;
    end else if (en) begin
      hidden_reg <= din + 8'h03;
      dout       <= hidden_comb;
    end
  end

  // Report 1 (first in create_seq): prints unpublished hidden_reg & hidden_comb
  always_ff @(negedge clk) begin
    if (rst_n && en && (hidden_reg[3:0] == 4'h7))
      $display("%m %0t R1 hreg=%h hcomb=%h din=%h",
               $time, hidden_reg, hidden_comb, din);
  end

  // Report 2 (second in create_seq, same domain): immediate assert checking X/Z
  always_ff @(negedge clk) begin
    if (rst_n && en)
      assert (hidden_reg !== 8'h27 && !$isunknown(hidden_reg))
        else $error("%m %0t R2_ASSERT hreg=%h hcomb=%h",
                    $time, hidden_reg, hidden_comb);
  end

  // Report 3 (third in create_seq, same domain): fires on same cycle as R1/R2
  always_ff @(negedge clk) begin
    if (rst_n && en && (hidden_reg == 8'h27))
      $display("%m %0t R3 hreg=%h", $time, hidden_reg);
  end

  // Dead report proc: constant-false parameter guard
  always_ff @(negedge clk) begin
    if (VERBOSE && hidden_reg != 8'h00)
      $display("DEAD_NEVER_SEEN %h", hidden_reg);
  end
endmodule

module vlog_island_report4;
  logic       clk = 0;
  logic       rst_n = 0;
  logic       en = 0;
  logic [7:0] din = 8'h00;
  wire  [7:0] dout;

  rep4_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    // Run enough clean 2-state cycles to allow speculative 2-state promotion
    repeat (8) begin
      @(posedge clk); en <= 1; din <= 8'h10;
    end
    // Trigger R1 only (hidden_reg = 0x17)
    @(posedge clk); din <= 8'h14;
    // Trigger R1 + R2 + R3 simultaneously in same domain (hidden_reg = 0x27)
    @(posedge clk); din <= 8'h24;
    // Trigger X/Z deopt + immediate assert failure on X
    @(posedge clk); din <= 8'hxx;
    // Recover back to clean 0/1
    @(posedge clk); din <= 8'h04;
    @(posedge clk); en <= 0;
    @(posedge clk); #1;
    $display("DONE dout=%h", dout);
    $finish;
  end
endmodule
