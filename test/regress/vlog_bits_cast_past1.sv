// Verify $bits() in constant expressions accepts nested type() references,
// static casts, and SVA sampled value functions such as $past() / $rose().

module vlog_bits_cast_past1;
  logic       clk = 0;
  logic [7:0] data = 8'h5a;
  int         x;

  localparam int W_NESTED = $bits(type(type(x)));
  localparam int W_CAST   = $bits(shortint'(x));
  localparam int W_WIDTH  = $bits(12'(x));
  localparam int W_PAST   = $bits($past(data));
  localparam int W_ROSE   = $bits($rose(data[0]));

  always #5 clk = ~clk;

  assert property (@(posedge clk) {16-$bits($past(data)){1'b1}} != 0);

  initial begin
    if (W_NESTED !== 32 || W_CAST !== 16 || W_WIDTH !== 12
        || W_PAST !== 8 || W_ROSE !== 1)
      $fatal(1, "bits mismatch: %0d %0d %0d %0d %0d",
             W_NESTED, W_CAST, W_WIDTH, W_PAST, W_ROSE);
    #12;
    $display("PASSED");
    $finish;
  end
endmodule
