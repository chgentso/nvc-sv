module sva_fast3_wrap (
  input logic clk_i,
  input logic rst_ni,
  input logic [3:0] data_i
);
  // Checker-only module (0 RTL procs): tests checker-only island creation
  WrapKnown_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                !$isunknown(data_i))
               else $display("FAIL WrapKnown_A @%0t", $time);
endmodule

module sva_fast3_dut #(
  parameter bit EN_GEN = 1'b1
) (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic       req_i,
  input  logic       gnt_i,
  input  logic [3:0] d_i,
  output logic [3:0] q_o
);
  // Internal unpublished signals read only by C-cones (and one read in action)
  logic [3:0] pipe_d;
  logic [3:0] pipe_q;
  logic       act_sig;

  assign pipe_d  = d_i + 4'd1;
  assign act_sig = req_i ^ gnt_i;

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      pipe_q <= 4'd0;
      q_o    <= 4'd0;
    end else begin
      pipe_q <= pipe_d;
      q_o    <= pipe_q;
    end
  end

  // Multi-tick $past(x, 1) and $past(x, 2) on unpublished internal signal
  Past2_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                            req_i |-> ##2 (q_o == $past(pipe_d, 2)))
           else $display("FAIL Past2_A act=%b @%0t", act_sig, $time);

  // $rose, $fell, $stable, $changed
  RoseFell_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               $rose(req_i) |=> ($fell(req_i) || $stable(req_i)))
              else $display("FAIL RoseFell_A @%0t", $time);

  Changed_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                              $changed(d_i) |-> gnt_i)
             else $display("FAIL Changed_A @%0t", $time);

  // Explicit ##1 and ##2 sequence with failing case
  Delay2_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                             req_i |-> ##1 gnt_i ##1 (!req_i))
            else $display("FAIL Delay2_A @%0t", $time);

  // Generate-body C-cone
  if (EN_GEN) begin : gen_chk
    localparam int unsigned LIM = 4'd12;
    GenKnown_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                                 !$isunknown(q_o) && (q_o <= LIM))
                else $display("FAIL GenKnown_A @%0t", $time);
  end
endmodule

module vlog_sva_fast3;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic       req_i  = 1'b0;
  logic       gnt_i  = 1'b0;
  logic [3:0] d_i    = 4'd0;
  logic [3:0] q_o;

  sva_fast3_dut dut (.*);
  sva_fast3_wrap u_wrap (.clk_i(clk_i), .rst_ni(rst_ni), .data_i(d_i));

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // Cycle 1: d_i changes with gnt_i=1 (Changed_A passes), req_i rises
    d_i   = 4'd3;
    gnt_i = 1'b1;
    req_i = 1'b1;
    @(negedge clk_i);

    // Cycle 2: d_i changes with gnt_i=0 (Changed_A fails!), req_i stays 1
    // (Delay2_A will fail at cycle 3 because gnt_i=0 at cycle 2!)
    d_i   = 4'd5;
    gnt_i = 1'b0;
    @(negedge clk_i);

    // Cycle 3: req_i falls, d_i goes to 13 -> pipe_d=14 -> q_o=14 (GenKnown_A fails!)
    req_i = 1'b0;
    d_i   = 4'd13;
    gnt_i = 1'b1;
    @(negedge clk_i);

    // Cycle 4: inject X on d_i -> WrapKnown_A fails!
    d_i   = 4'bxxxx;
    @(negedge clk_i);

    // Cycle 5: recover d_i
    d_i   = 4'd2;
    @(negedge clk_i);
    @(negedge clk_i);

    $display("DONE q=%0d", q_o);
    $finish;
  end
endmodule
