module sva_fast5_prod (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic [7:0] d_i,
  output logic [7:0] bus_o,
  output logic       vld_o
);
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      bus_o <= 8'h00;
      vld_o <= 1'b0;
    end else begin
      bus_o <= d_i;
      vld_o <= |d_i;
    end
  end
endmodule

module sva_fast5_cons (
  input  logic       clk_i,
  input  logic       rst_ni,
  input  logic [7:0] bus_i,
  input  logic       vld_i,
  output logic [7:0] sum_o
);
  // Note: bus_i is ONLY read by C-cone & FF (not comb), testing direct-wire
  // shadow snapshotting (RT_IDIR_NOWAKE) and speculative 2-state deopt!
  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni)
      sum_o <= 8'h00;
    else if (vld_i)
      sum_o <= sum_o + bus_i;
  end

  BusKnown_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               !$isunknown(bus_i))
              else $display("FAIL BusKnown_A @%0t", $time);

  VldMatch_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                               vld_i |-> (bus_i != 8'h00))
              else $display("FAIL VldMatch_A @%0t", $time);

  SumInc_A: assert property (@(posedge clk_i) disable iff (!rst_ni)
                             $rose(vld_i) |=> (sum_o != 8'h00))
            else $display("FAIL SumInc_A @%0t", $time);
endmodule

module vlog_sva_fast5;
  logic       clk_i  = 1'b0;
  logic       rst_ni = 1'b0;
  logic [7:0] d_i    = 8'h00;
  logic [7:0] bus_w;
  logic       vld_w;
  logic [7:0] sum_o;

  sva_fast5_prod u_prod (.clk_i, .rst_ni, .d_i, .bus_o(bus_w), .vld_o(vld_w));
  sva_fast5_cons u_cons (.clk_i, .rst_ni, .bus_i(bus_w), .vld_i(vld_w), .sum_o);

  always #5 clk_i = ~clk_i;

  initial begin
    @(negedge clk_i);
    rst_ni = 1'b1;

    // 2-state clean cycles (allows speculative 2-state promotion)
    d_i = 8'h05;
    @(negedge clk_i);
    d_i = 8'h03;
    @(negedge clk_i);
    d_i = 8'h00;
    @(negedge clk_i);
    d_i = 8'h02;
    @(negedge clk_i);

    // Inject X to force speculative 2-state deopt + BusKnown_A failure
    d_i = 8'hxx;
    @(negedge clk_i);
    d_i = 8'h01;
    @(negedge clk_i);
    @(negedge clk_i);

    $display("DONE sum=%h", sum_o);
    $finish;
  end
endmodule
