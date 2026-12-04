// A combinational always @(...) block over flip-flops that a reset keeps
// at 0: its default branch sets an output another flip-flop reads.  In
// four-state the reset changes the flip-flops from x and wakes the block;
// with --2state they stay 0 and only --2state-time0 runs it
module vlog_2state_t0c906;
  reg clk = 0, rst_b = 1;
  reg [1:0] fa;
  reg fb, seen;
  reg inv;

  always #5 clk = ~clk;

  always @(posedge clk or negedge rst_b)
    if (!rst_b) begin
      fa <= 2'b00;
      fb <= 1'b0;
      seen <= 1'b0;
    end
    else if (inv)
      seen <= 1'b1;

  always @(fa or fb)
    case ({fa, fb})
      3'b100: inv = 1'b0;
      3'b010: inv = 1'b0;
      default: inv = 1'b1;
    endcase

  initial begin
    #1 rst_b = 0;
    #2 rst_b = 1;
    #30 $display("inv=%b seen=%b", inv, seen);
    $finish;
  end
endmodule
