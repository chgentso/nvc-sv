// A concurrent assertion with a message in a module whose runtime local
// parameter differs between instances is kept as an observer of a core
// region; the VPI parameter value of the message call must not crash

module svcore_obsparam1_arb #(parameter int N = 2, parameter bit Flag = 1'b0)
  (input logic clk, input logic rst, input logic [N-1:0] req,
   output logic [N-1:0] gnt);
  localparam int W = $clog2(N) + 1;
  localparam bit [W-1:0] Mask = {W{Flag}};

  always_ff @(posedge clk)
    if (rst) gnt <= '0;
    else gnt <= req & ~(req - 1'b1);

  assert property (@(posedge clk) disable iff (rst) $onehot0(gnt))
    else $error("grant not one-hot, W=%0d", W);
endmodule

module svcore_obsparam1;
  logic clk = 0, rst = 1;
  logic [1:0] req2, gnt2;
  logic [3:0] req4, gnt4;

  svcore_obsparam1_arb #(.N(2), .Flag(1'b0)) u2 (clk, rst, req2, gnt2);
  svcore_obsparam1_arb #(.N(4), .Flag(1'b1)) u4 (clk, rst, req4, gnt4);

  always #5 clk = ~clk;

  initial begin
    req2 = 2'b11; req4 = 4'b1110;
    #12 rst = 0;
    #40 $display("gnt2=%b gnt4=%b", gnt2, gnt4);
    $finish;
  end
endmodule
