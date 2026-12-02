module svsim_sva_m6_1_dut #(
  parameter int MODE = 1
) (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic       clr_i,
  input  logic       req_i,
  input  logic       ack_i,
  input  logic [7:0] data_i,
  output logic [7:0] dout_o
);
  logic [7:0] stage_q;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      stage_q <= 8'h00;
      dout_o  <= 8'h00;
    end else begin
      stage_q <= data_i;
      dout_o  <= stage_q;
    end
  end

  if (MODE == 1) begin : gen_dev
    logic req_d;

    always_ff @(posedge clk_i or negedge rst_ni) begin
      if (!rst_ni)
        req_d <= 1'b0;
      else
        req_d <= req_i;
    end

    // Hops=1 parent-scope + hops=0 generate-local sampled signals + $past
    GenReqAck_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                  req_d |-> ack_i)
                 else $display("FAIL GenReqAck_A @%0t", $time);

    GenRoseData_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                    $rose(req_i) |=> (stage_q == $past(data_i)))
                   else $display("FAIL GenRoseData_A @%0t", $time);

    // Multi-signal disable iff inside generate block
    GenMultiDis_A: assert property (@(posedge clk_i) disable iff (!rst_ni || clr_i)
                                    req_i |=> ack_i)
                   else $display("FAIL GenMultiDis_A @%0t", $time);

    GenHit_C: cover property (@(posedge clk_i) disable iff (!rst_ni)
                              req_i && ack_i)
              $display("PASS GenHit_C @%0t", $time);

    if (1) begin : gen_inner
      // Nested if-generate (hops=2 to parent module signals!)
      NestedKnown_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                      req_i |-> !$isunknown(data_i))
                     else $display("FAIL NestedKnown_A @%0t", $time);

      NestedStable_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                       $rose(ack_i) |-> $stable(stage_q))
                      else $display("FAIL NestedStable_A @%0t", $time);
    end
  end

  // Unexpanded if-generate (contains a local function decl) + nested
  // if-generate exercising svsim-gen absorption with hops=1 and hops=2 refs.
  if (MODE == 1) begin : gen_sub
    function automatic logic id_fn(logic x);
      return x;
    endfunction

    SubMultiDis_A: assert property (@(posedge clk_i) disable iff (!rst_ni || clr_i)
                                    req_i |=> ack_i)
                   else $display("FAIL SubMultiDis_A @%0t", $time);

    SubHit_C: cover property (@(posedge clk_i) disable iff (!rst_ni)
                              req_i && ack_i)
              $display("PASS SubHit_C @%0t", $time);

    if (1) begin : gen_sub_inner
      SubNestedKnown_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                         req_i |-> !$isunknown(data_i))
                        else $display("FAIL SubNestedKnown_A @%0t", $time);
    end
  end
endmodule

module svsim_sva_m6_1;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic       clr_i  = 1'b0;
  logic       req_i  = 1'b0;
  logic       ack_i  = 1'b0;
  logic [7:0] data_i = 8'h00;
  logic [7:0] dout_o;

  svsim_sva_m6_1_dut #(.MODE(1)) u_dut (
    .clk_i, .rst_ni, .clr_i, .req_i, .ack_i, .data_i, .dout_o
  );

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // Quiet idle stretch (exercises history-settle parking across clean cycles)
    repeat (6) @(negedge clk_i);

    // Valid handshake + cover hit
    req_i  = 1'b1;
    ack_i  = 1'b1;
    data_i = 8'h5a;
    @(negedge clk_i);
    req_i  = 1'b0;
    ack_i  = 1'b1;
    data_i = 8'h5a;
    @(negedge clk_i);

    // Trigger GenReqAck_A and GenMultiDis_A failures (ack_i=0)
    req_i  = 1'b1;
    ack_i  = 1'b0;
    data_i = 8'ha5;
    @(negedge clk_i);
    req_i  = 1'b0;
    ack_i  = 1'b0;
    @(negedge clk_i);

    // Start GenMultiDis_A attempt, then abort asynchronously with clr_i pulse
    req_i  = 1'b1;
    ack_i  = 1'b1;
    data_i = 8'h33;
    @(posedge clk_i);
    #2 clr_i = 1'b1;
    #2 clr_i = 1'b0;
    @(negedge clk_i);
    req_i  = 1'b0;
    ack_i  = 1'b0;
    @(negedge clk_i);

    // Trigger NestedKnown_A with unknown data_i
    req_i  = 1'b1;
    ack_i  = 1'b1;
    data_i = 8'hxx;
    @(negedge clk_i);
    req_i  = 1'b0;
    data_i = 8'h11;
    @(negedge clk_i);

    // Quiet tail
    repeat (4) @(negedge clk_i);
    $display("DONE dout=%h", dout_o);
    $finish;
  end
endmodule
