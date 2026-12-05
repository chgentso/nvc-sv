// A table copied from a parameter into a variable nothing writes again,
// read by an always block whose event control does not name it, and a
// polarity flag of a flop in another such variable: svsim runs both
// blocks; the output equals --rtl-islands=off.
module svsim_constvar1_tab #(parameter [7:0] INIT = 8'h00,
                             parameter [0:0] INV = 1'b0)
  (output o, output q, input clk, input [2:0] s);
  reg [7:0] init_r = INIT;
  reg [0:0] inv_r = INV;
  reg o_r, q_r = 1'b0;
  assign o = o_r;
  assign q = q_r;

  always @(s)
    if (^s === 1'bx)
      o_r = (&init_r || ~|init_r) ? init_r[0] : 1'bx;
    else
      o_r = init_r[s];

  always @(posedge clk)
    q_r <= o_r ^ inv_r;
endmodule

module svsim_constvar1;
  reg clk = 0;
  reg [2:0] s = 0;
  wire o1, o2, o3, q1, q2, q3;
  integer i;

  svsim_constvar1_tab #(8'h96, 1'b0) u1 (o1, q1, clk, s);
  svsim_constvar1_tab #(8'hff, 1'b1) u2 (o2, q2, clk, s);
  svsim_constvar1_tab #(8'h3c, 1'b1) u3 (o3, q3, clk, s);

  always #5 clk = ~clk;

  always @(o1 or o2 or o3 or q1 or q2 or q3)
    $display("%0t s=%b o=%b%b%b q=%b%b%b", $time, s, o1, o2, o3, q1, q2, q3);

  initial begin
    // Away from the clock edges (at 5 + 10k)
    #2;
    for (i = 0; i < 12; i = i + 1)
      #10 s = i % 3 == 2 ? 3'b1x0 : i * 5;
    #5 $finish;
  end
endmodule
