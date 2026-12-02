// Concurrent SVA C-cones in svsim: $assertoff / $asserton / $assertkill,
// assume property, strong(...) end-of-sim flush, and persisted elab MIR
// across separate -e / -r invocations.

module svsim_sva_fast3_dut (
  input  logic clk_i,
  input  logic rst_ni,
  input  logic a_i,
  input  logic b_i,
  output logic q_o
);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni)
      q_o <= 1'b0;
    else
      q_o <= a_i ^ b_i;
  end

  // Controlled by $assertoff / $asserton
  CtrlOff_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                              a_i |-> b_i)
             else $display("FAIL CtrlOff_A @%0t", $time);

  // Pending attempt killed by $assertkill
  CtrlKill_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               a_i |=> b_i)
              else $display("FAIL CtrlKill_A @%0t", $time);

  // assume property
  InAssume_M: assume property (@(posedge clk_i) disable iff (!rst_ni)
                               a_i |-> (b_i || q_o))
              else $display("FAIL InAssume_M @%0t", $time);

  // strong(...) flushed at $finish
  EndStrong_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                a_i |-> strong(##1 b_i ##1 q_o))
               else $display("FAIL EndStrong_A @%0t", $time);
endmodule

module svsim_sva_fast3;
  logic clk_i  = 1'b0;
  logic rst_ni = 1'b0;
  logic a_i    = 1'b0;
  logic b_i    = 1'b0;
  wire  q_o;

  svsim_sva_fast3_dut dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // 1. Trigger CtrlOff_A fail while on
    a_i = 1'b1;
    b_i = 1'b0;
    @(negedge clk_i);

    // 2. Kill pending CtrlKill_A and turn off CtrlOff_A
    $assertkill(0, dut.CtrlKill_A);
    $assertoff(0, dut.CtrlOff_A);
    @(negedge clk_i);

    // 3. Re-enable both and verify CtrlOff_A & CtrlKill_A fire again
    $asserton(0, dut.CtrlOff_A);
    $asserton(0, dut.CtrlKill_A);
    a_i = 1'b1;
    b_i = 1'b0;
    @(negedge clk_i);
    a_i = 1'b0;
    b_i = 1'b0;
    @(negedge clk_i);

    // 4. Leave EndStrong_A pending at $finish
    a_i = 1'b1;
    b_i = 1'b1;
    @(negedge clk_i);
    $display("DONE q=%b", q_o);
    $finish;
  end
endmodule
