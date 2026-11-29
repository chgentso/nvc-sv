// Processes in generate scopes run as cones of --sv-engine=fast: nested
// for-generate assignments to bits of memory elements, a net declared in
// each iteration feeding a flip-flop of the same iteration, an if-generate
// always_comb block, a shared generate body (one body for all iterations)
// and a generate-scope net read by the testbench through a hierarchical
// name.  Compared with --rtl-islands=off per time step.

module g1_arb #(parameter N = 4, parameter W = 3)
  (input logic clk, input logic rst_n,
   input logic [N*W-1:0] prio, input logic [N-1:0] req,
   output logic [N-1:0] sel, output logic [W-1:0] best, output logic any);

  wire [(1<<W)-1:0] exp_prio [N-1:0];
  wire [N-1:0]      pos [(1<<W)-1:0];
  logic [N-1:0]     q;

  genvar i, j;
  generate
    for (i = 0; i < N; i = i + 1) begin : EXP_I
      for (j = 0; j < (1<<W); j = j + 1) begin : EXP_J
        assign exp_prio[i][j] = req[i] && (prio[i*W +: W] == j);
      end
    end
    for (i = 0; i < N; i = i + 1) begin : REV_I
      for (j = 0; j < (1<<W); j = j + 1) begin : REV_J
        assign pos[j][i] = exp_prio[i][j];
      end
    end
    for (i = 0; i < N; i = i + 1) begin : REG
      wire t;
      assign t = |prio[i*W +: W] & req[i];
      always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) q[i] <= 1'b0;
        else        q[i] <= t;
    end
  endgenerate

  generate
    if (W > 2) begin : WIDE
      always_comb begin
        best = '0;
        for (int k = 0; k < (1<<W); k++)
          if (|pos[k]) best = k[W-1:0];
      end
    end
    else begin : NARROW
      assign best = '0;
    end
  endgenerate

  assign sel = q;
  assign any = |req;
endmodule

module svsim_gen1;
  logic clk = 0, rst_n = 0;
  logic [11:0] prio;
  logic [3:0] req;
  wire [3:0] sel;
  wire [2:0] best;
  wire any;

  g1_arb u(.clk, .rst_n, .prio, .req, .sel, .best, .any);

  always #5 clk = !clk;

  initial begin
    prio = 12'o1234;
    req = 4'b0000;
    #12 rst_n = 1;
    repeat (12) begin
      @(negedge clk);
      $display("%0t sel=%b best=%0d any=%b t2=%b", $time, sel, best, any,
               u.REG[2].t);
      prio = {prio[8:0], prio[11:9]} ^ {9'd0, req[2:0]};
      req = req + 4'd3;
    end
    $finish;
  end
endmodule
