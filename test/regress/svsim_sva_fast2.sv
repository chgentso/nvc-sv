// Concurrent SVA C-cones in svsim: $past/$rose/$fell/$stable/$changed
// (over both input ports and initialised internal registers), plus async
// disable iff (both pure engine disable_in_engine with an inter-edge pulse
// and reconvergent combinational !disable_in_engine).

module svsim_sva_fast2_dut (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic       en_i,
  input  logic       a_i,
  input  logic       b_i,
  input  logic [7:0] val_i,
  output logic [7:0] q_o
);
  logic       init_hi = 1'b1;
  logic [7:0] pipe_q  = 8'h10;
  logic       reconv_dis;

  assign reconv_dis = a_i ^ b_i;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      pipe_q  <= 8'h10;
      q_o     <= 8'h00;
      init_hi <= 1'b1;
    end else begin
      pipe_q  <= val_i;
      q_o     <= pipe_q;
      init_hi <= en_i;
    end
  end

  // 1. $past(val_i) and $past(val_i, 2)
  Past_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                           en_i |-> ($past(val_i) != 8'hEE)
                                    && ($past(val_i, 2) != 8'hDD))
          else $display("FAIL Past_A @%0t", $time);

  // 2. $rose / $fell on input port and initialised internal variable
  RoseFell_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               $rose(en_i) |-> !($fell(init_hi)))
              else $display("FAIL RoseFell_A @%0t", $time);

  // 3. $stable / $changed
  StableChg_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                $changed(pipe_q) |-> !$stable(pipe_q))
               else $display("FAIL StableChg_A @%0t", $time);

  // 4. $stable failing when signal changes
  MustHold_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               (val_i == 8'h77) |-> $stable(pipe_q))
              else $display("FAIL MustHold_A @%0t", $time);

  // 5. Async disable_in_engine: pending |=> aborted by rst_ni pulse between edges
  AsyncPure_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                a_i |=> b_i)
               else $display("FAIL AsyncPure_A @%0t", $time);

  // 6. Reconvergent combinational disable iff (!disable_in_engine)
  ReconvDis_A: assert property (@(posedge clk_i) disable iff (reconv_dis)
                                a_i |=> (q_o == 8'h55))
               else $display("FAIL ReconvDis_A @%0t", $time);
endmodule

module svsim_sva_fast2;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic       en_i   = 1'b0;
  logic       a_i    = 1'b0;
  logic       b_i    = 1'b0;
  logic [7:0] val_i  = 8'h11;
  wire  [7:0] q_o;

  svsim_sva_fast2_dut dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // Cycle 1: en rises (0->1), init_hi is 1
    en_i  = 1'b1;
    val_i = 8'h22;
    @(negedge clk_i);

    // Cycle 2: load 0xDD then 0xEE to trigger Past_A
    val_i = 8'hDD;
    @(negedge clk_i);
    val_i = 8'hEE;
    @(negedge clk_i);
    val_i = 8'h33;   // $past(val_i)==EE and $past(val_i,2)==DD -> FAIL Past_A
    @(negedge clk_i);
    val_i = 8'h77;   // pipe_q changed (EE->33) -> FAIL MustHold_A
    @(negedge clk_i);

    // Start pending AsyncPure_A attempt (a=1, b=0), then glitch rst_ni low
    // and back high BETWEEN posedges: must abort pending attempt!
    en_i  = 1'b0;
    val_i = 8'h44;
    a_i   = 1'b1;
    b_i   = 1'b0;
    @(posedge clk_i);
    #2 rst_ni = 1'b0;
    #2 rst_ni = 1'b1;   // Back to 1 before next posedge!
    #1 a_i = 1'b0;      // New attempt does not start, aborted one must not fail
    @(negedge clk_i);

    // Now start AsyncPure_A without reset pulse -> must fail on next posedge
    a_i = 1'b1;
    b_i = 1'b0;
    @(negedge clk_i);
    a_i = 1'b0;
    @(negedge clk_i);

    // ReconvDis_A: a=1, b=1 => reconv_dis=0 -> starts pending attempt;
    // then glitch b=0 -> reconv_dis=1 between edges -> aborts pending attempt!
    a_i = 1'b1;
    b_i = 1'b1;
    @(posedge clk_i);
    #2 b_i = 1'b0;
    #2 b_i = 1'b1;
    #1 a_i = 1'b0;
    b_i = 1'b0;
    @(negedge clk_i);

    // ReconvDis_A without glitch -> must fail (q_o != 8'h55)
    a_i = 1'b1;
    b_i = 1'b1;
    @(negedge clk_i);
    a_i = 1'b0;
    b_i = 1'b0;
    @(negedge clk_i);

    $display("DONE q=%h", q_o);
    $finish;
  end
endmodule
