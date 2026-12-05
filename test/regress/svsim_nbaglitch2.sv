// Mutually exclusive if/else NBAs in an FF cone must not be treated as
// multi-NBA glitches (which would call x_svsim_glitch and re-arm the FF).
// Sequential NBAs in the same branch must still preserve glitch semantics.

module svsim_nbaglitch2_ff (
  input  logic clk,
  input  logic rst,
  input  logic ce,
  input  logic d,
  output logic q
);
  always @(posedge clk) begin
    if (rst)
      q <= 1'b0;
    else if (ce)
      q <= d;
  end
endmodule

module svsim_nbaglitch2;
  logic clk = 0;
  logic rst = 1;
  logic ce  = 0;
  logic d   = 0;
  wire  q;

  svsim_nbaglitch2_ff u_ff (.clk(clk), .rst(rst), .ce(ce), .d(d), .q(q));

  always #5 clk = ~clk;

  initial begin
    #10; rst = 0; ce = 1; d = 1;
    #10; $display("t=%0t q=%b", $time, q);
    repeat (10) #10;
    $display("t=%0t q=%b", $time, q);
    d = 0;
    #10; $display("t=%0t q=%b", $time, q);
    $finish;
  end
endmodule
