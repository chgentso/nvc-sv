// Verify M6a feature 2: hoisted edge* expression deduplication, island fusion,
// VCD wave hiding, t=0 parity with both 4-state and 2-state clocks, and
// NVC_CHECKER_VERIFY=1.

module dut_edge #(
  parameter bit EN_GEN = 1
) (
  input  logic clk,
  input  logic rst_n,
  input  logic d,
  input  logic en
);
  // Three properties sharing @(posedge !clk) across module and if-generate
  NegClk1_A: assert property (@(posedge !clk) disable iff (!rst_n)
      d == 1'b1)
    else $display("FAIL NegClk1_A @%0t", $time);

  if (EN_GEN) begin : gen_on
    NegClk2_A: assert property (@(posedge !clk) disable iff (!rst_n || !en)
        d == 1'b1)
      else $display("FAIL NegClk2_A @%0t", $time);

    NegClk3_C: cover property (@(posedge !clk) disable iff (!rst_n)
        d == 1'b0)
      $display("COV NegClk3_C @%0t", $time);
  end else begin : gen_off
    DeadNegClk_C: cover property (@(posedge !clk) disable iff (!rst_n)
        d == 1'b1);
  end
endmodule

module dut_edge_nodis (
  input  logic clk,
  input  logic d
);
  // No disable iff: exercises t=0 Z->1 parity even when parent clock is 2-state bit
  T0Check_A: assert property (@(posedge !clk) d === 1'b1)
    else $display("FAIL T0Check_A @%0t", $time);
endmodule

module vlog_sva_m6_2;
  logic clk = 1'b0;
  bit   bclk = 1'b0;
  logic rst_n = 1'b0;
  logic d = 1'b1;
  logic en = 1'b1;

  always #5 clk = ~clk;
  always #5 bclk = ~bclk;

  dut_edge #(.EN_GEN(1)) u_dut (
    .clk(clk), .rst_n(rst_n), .d(d), .en(en)
  );

  dut_edge_nodis u_nodis (
    .clk(bclk), .d(d)
  );

  initial begin
    @(posedge clk);
    rst_n = 1'b1;

    // d=0 with en=0: NegClk1_A fails, NegClk2_A disabled, NegClk3_C covered
    @(posedge clk);
    d = 1'b0; en = 1'b0;
    @(negedge clk);

    // d=0 with en=1: both NegClk1_A and NegClk2_A fail
    @(posedge clk);
    en = 1'b1;
    @(negedge clk);

    // Restore d=1
    @(posedge clk);
    d = 1'b1;
    @(negedge clk);

    @(posedge clk);
    $display("DONE");
    $finish;
  end
endmodule
