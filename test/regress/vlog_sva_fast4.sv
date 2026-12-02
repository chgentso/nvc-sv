module sva_fast4_dut (
  input  logic clk_i,
  input  logic rst_ni,
  input  logic dis_a_i,
  input  logic dis_b_i,
  input  logic req_i,
  input  logic ack_i,
  output logic q_o
);
  logic comb_dis;
  assign comb_dis = dis_a_i ^ dis_b_i;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni)
      q_o <= 1'b0;
    else
      q_o <= req_i & ack_i;
  end

  // Simple engine-handled 1-bit disable iff (tests sticky async pulse disable=2!)
  EngDis_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                             req_i |=> ack_i)
            else $display("FAIL EngDis_A @%0t", $time);

  // Reconvergent comb disable iff (tests kernel $disable_watch sticky disable=2!)
  CombDis_A: assert property (@(posedge clk_i) disable iff (comb_dis)
                              req_i |=> ack_i)
             else $display("FAIL CombDis_A @%0t", $time);

  // Assertion with pass + fail actions for $assertcontrol / $assertkill
  CtrlPass_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               req_i |-> ack_i)
              $display("PASS CtrlPass_A @%0t", $time);
              else $display("FAIL CtrlPass_A @%0t", $time);

  // Cover with action block and cover without action block
  CovAct_C: cover property (@(posedge clk_i) disable iff (!rst_ni)
                            req_i && ack_i)
            $display("COVER CovAct_C @%0t", $time);

  CovQuiet_C: cover property (@(posedge clk_i) disable iff (!rst_ni)
                              req_i && !ack_i);
endmodule

module vlog_sva_fast4;
  logic clk_i   = 1'b0;
  logic rst_ni  = 1'b0;
  logic dis_a_i = 1'b0;
  logic dis_b_i = 1'b0;
  logic req_i   = 1'b0;
  logic ack_i   = 1'b0;
  logic q_o;

  sva_fast4_dut dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // 1) Start req_i=1, ack_i=0 (arms EngDis_A & CombDis_A; fails CtrlPass_A)
    req_i = 1'b1;
    ack_i = 1'b0;
    @(posedge clk_i);
    // Async inter-clock reset pulse on rst_ni between posedge and next posedge!
    // Must abort in-flight EngDis_A attempt (disable=2), NOT CombDis_A, AND
    // still start a fresh EngDis_A attempt on the next posedge!
    #2 rst_ni = 1'b0;
    #2 rst_ni = 1'b1;
    @(negedge clk_i);
    // Next posedge: CombDis_A fails (ack_i=0), EngDis_A was aborted by pulse
    // but starts a NEW attempt because req_i=1 (which will fail next cycle!)
    @(negedge clk_i);
    // Now ack_i=0 with no pulse -> BOTH EngDis_A and CombDis_A fail!
    req_i = 1'b0;
    @(negedge clk_i);

    // 2) Start req_i=1 again, then inter-clock pulse on comb_dis (dis_a_i)
    req_i = 1'b1;
    ack_i = 1'b0;
    @(posedge clk_i);
    #2 dis_a_i = 1'b1;
    #2 dis_a_i = 1'b0;
    @(negedge clk_i);
    // CombDis_A aborted by comb_dis pulse, EngDis_A fails!
    req_i = 1'b0;
    @(negedge clk_i);

    // 3) Test $assertkill on pending attempt + $assertoff/$asserton + $assertcontrol
    req_i = 1'b1;
    ack_i = 1'b0;
    @(posedge clk_i);
    #2 $assertkill(0, dut.EngDis_A);
    @(negedge clk_i);
    // EngDis_A was killed, then switch off pass action on CtrlPass_A
    $assertcontrol(7, 1, 1, 0, dut.CtrlPass_A); // PASSOFF
    ack_i = 1'b1;
    @(negedge clk_i);
    // Re-enable pass action -> PASS CtrlPass_A + COVER CovAct_C print
    $assertcontrol(6, 1, 1, 0, dut.CtrlPass_A); // PASSON
    @(negedge clk_i);

    $display("DONE q=%b", q_o);
    $finish;
  end
endmodule
