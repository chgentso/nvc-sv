module sva_fast1_dut (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic       req_i,
  input  logic       en_i,
  input  logic [7:0] data_i,
  output logic       gnt_o,
  output logic       ack_o,
  output logic [7:0] q_o
);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      gnt_o <= 1'b0;
      ack_o <= 1'b0;
      q_o   <= 8'h00;
    end else begin
      gnt_o <= req_i & en_i;
      ack_o <= gnt_o;
      q_o   <= data_i;
    end
  end

  // OpenTitan prim_assert-shaped concurrent assertions
  KnownQ_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                             !$isunknown(q_o))
            else $display("FAIL KnownQ @%0t", $time);

  ImplOver_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                               req_i |-> gnt_o)
              else $display("FAIL ImplOver @%0t", $time);

  ImplNon_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                              req_i |=> ack_o)
             else $display("FAIL ImplNon @%0t", $time);

  RosePast_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                               $rose(req_i) |-> ($past(data_i) == 8'h00 || en_i))
              else $display("FAIL RosePast @%0t", $time);

  CovReqGnt_C: cover property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)
                               req_i && gnt_o)
               $display("COVER ReqGnt @%0t", $time);
endmodule

module vlog_sva_fast1;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic       req_i  = 1'b0;
  logic       en_i   = 1'b0;
  logic [7:0] data_i = 8'h00;
  logic       gnt_o, ack_o;
  logic [7:0] q_o;

  sva_fast1_dut dut (.*);

  always #5 clk_i = ~clk_i;

  initial begin
    // In reset: all assertions disabled even with unknown data
    data_i = 8'hxx;
    repeat (2) @(negedge clk_i);

    // Release reset with known data
    data_i = 8'h00;
    rst_ni = 1'b1;
    @(negedge clk_i);

    // Cycle 1: req rises with en=1 -> gnt_o still 0 so ImplOver fails, RosePast passes
    req_i  = 1'b1;
    en_i   = 1'b1;
    data_i = 8'h11;
    @(negedge clk_i);

    // Cycle 2: gnt_o=1 -> ImplOver passes, CovReqGnt hits, ImplNon checks ack_o (0 -> fail)
    @(negedge clk_i);

    // Cycle 3: ack_o=1 -> ImplNon passes, CovReqGnt hits again
    req_i  = 1'b0;
    en_i   = 1'b0;
    @(negedge clk_i);

    // Cycle 4: req rises again while past(data_i)==0x11 and en_i==0 -> RosePast fails
    req_i  = 1'b1;
    @(negedge clk_i);

    // Cycle 5: drive X into q_o -> KnownQ fails on following cycle
    req_i  = 1'b0;
    data_i = 8'hxx;
    @(negedge clk_i);
    @(negedge clk_i);

    $display("DONE q=%h gnt=%b ack=%b", q_o, gnt_o, ack_o);
    $finish;
  end
endmodule
