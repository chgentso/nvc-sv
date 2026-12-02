// svsim M3 clocked R-cone test 1:
// - clocked $display/$error with %m and $time
// - constant-false dead guard (report_dead)
// - passing/failing immediate assert & assume
// - unpublished internal net driven by svsim FF/assign, read ONLY by R-cone
// - repeated firing across consecutive clock edges with constant inputs (last_hit != 0)
// - multiple R-cones firing on the same clock edge in create_seq order

module svsim_rep1_dut #(
  parameter bit VERBOSE_P = 1'b0
) (
  input  logic       clk,
  input  logic       rst_n,
  input  logic       en,
  input  logic       const_fire,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  // Internal unpublished register & combinational wire: ONLY read by R-cones
  logic [7:0] secret_reg;
  logic [7:0] secret_comb;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      dout       <= 8'h00;
      secret_reg <= 8'h10;
    end
    else if (en) begin
      dout       <= din;
      secret_reg <= secret_reg + 8'h01;
    end
  end

  assign secret_comb = secret_reg ^ 8'h55;

  // R-cone 1: reads unpublished nets (secret_reg, secret_comb); must see
  // pre-edge values BEFORE secret_reg <= secret_reg + 1 commits!
  always_ff @(posedge clk) begin
    if (rst_n && en)
      $display("%m: @%0t R1 secret_reg=%h secret_comb=%h din=%h",
               $time, secret_reg, secret_comb, din);
  end

  // R-cone 2: fires on consecutive clock edges even while const_fire stays 1
  // (exercises last_hit != 0 re-arming, then armed skipping when const_fire == 0)
  always_ff @(posedge clk) begin
    if (rst_n && const_fire)
      $display("%m: @%0t R2 const_fire=1", $time);
  end

  // R-cone 3: immediate assert with pass and fail actions + assume
  always_ff @(negedge clk) begin
    if (rst_n) begin
      assert (din < 8'hf0) else $error("R3_FAIL din=%h", din);
      assume (din != 8'hff) else $error("R3_ASSUME din=%h", din);
    end
  end

  // R-cone 4: constant-false guard (dead_report)
  always_ff @(posedge clk) begin
    if (VERBOSE_P && en)
      $display("DEAD_NEVER_PRINTED din=%h", din);
  end
endmodule

module svsim_report1;
  logic       clk = 0;
  logic       rst_n = 0;
  logic       en = 0;
  logic       const_fire = 0;
  logic [7:0] din = 8'h00;
  wire  [7:0] dout;

  svsim_rep1_dut dut (.*);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    // Constant const_fire=1 across 4 consecutive posedges (inputs unchanged!)
    @(negedge clk); const_fire = 1; en = 1; din = 8'h21;
    @(negedge clk); // edge 2: inputs completely unchanged!
    @(negedge clk); // edge 3: inputs completely unchanged!
    @(negedge clk); // edge 4: inputs completely unchanged!
    // Drop const_fire=0, en=0 for 3 edges (armed skipping active)
    @(negedge clk); const_fire = 0; en = 0; din = 8'h30;
    @(negedge clk);
    @(negedge clk);
    // Re-enable + trigger immediate assert & assume failures
    @(negedge clk); const_fire = 1; en = 1; din = 8'hf5;
    @(negedge clk); din = 8'hff;
    @(negedge clk); const_fire = 0; en = 0; din = 8'h11;
    @(posedge clk); #1;
    $display("DONE dout=%h", dout);
    $finish;
  end
endmodule
