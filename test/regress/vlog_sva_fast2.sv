module sva_fast2_dut (
  input  logic clk_i,
  input  logic rst_ni,
  input  logic a_i,
  input  logic b_i,
  output logic q_o
);
  logic dis_comb;
  assign dis_comb = a_i ^ b_i;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni)
      q_o <= 1'b0;
    else
      q_o <= a_i & b_i;
  end

  // C-cone controlled by $assertoff / $asserton / $assertkill
  Ctrl_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                           a_i |-> b_i)
          else $display("FAIL Ctrl_A @%0t", $time);

  // C-cone with reconvergent comb disable iff (keeps kernel $disable_watch)
  CombDis_A: assert property (@(posedge clk_i) disable iff (dis_comb)
                              a_i |-> q_o)
             else $display("FAIL CombDis_A @%0t", $time);

  // Strong sequence flushed at end of simulation (sva_finish)
  StrongEnd_A: assert property (@(posedge clk_i)
                                a_i |-> strong(##1 b_i ##1 q_o))
               else $display("FAIL StrongEnd_A @%0t", $time);

  // Kernel fallback ($sampled in action block)
  KernSamp_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                               a_i |-> q_o)
              else $display("FAIL KernSamp_A a=%b @%0t", $sampled(a_i), $time);
endmodule

module vlog_sva_fast2;
  logic clk_i  = 1'b0;
  logic rst_ni = 1'b0;
  logic a_i    = 1'b0;
  logic b_i    = 1'b0;
  logic q_o;

  sva_fast2_dut dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // Trigger Ctrl_A fail (a=1, b=0) -> dis_comb=1 disables CombDis_A
    a_i = 1'b1;
    b_i = 1'b0;
    @(negedge clk_i);

    // Switch Ctrl_A off: must suppress Ctrl_A fail
    $assertoff(0, dut.Ctrl_A);
    @(negedge clk_i);

    // Switch Ctrl_A back on and drive a=1, b=1 -> CombDis_A enabled, fails while q_o=0
    $asserton(0, dut.Ctrl_A);
    b_i = 1'b1;
    @(negedge clk_i);

    // Trigger Ctrl_A fail again (a=1, b=0) -> proves $asserton restored it
    b_i = 1'b0;
    @(negedge clk_i);

    // End with pending strong sequence attempt (StrongEnd_A)
    $display("DONE q=%b", q_o);
    $finish;
  end
endmodule
