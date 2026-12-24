// Verify labeled single-item generate blocks (such as labeled concurrent
// assertions) parse cleanly without an enclosing begin/end (IEEE 1800-2017 27.5).

module vlog_gen_label_assert1;
  localparam int SEL = 1;
  logic clk = 0;
  logic sig = 1;

  always #5 clk = ~clk;

  property p_high(logic x);
    @(posedge clk) x === 1'b1;
  endproperty

  if (SEL)
    a_then: assert property (p_high(sig));
  else
    a_else: assert property (p_high(~sig));

  if (SEL)
    a_then2: assert property (p_high(sig))
      else $fatal(1, "assertion failed");
  else
    a_else2: assert property (p_high(~sig));

  initial begin
    #12;
    $display("PASSED");
    $finish;
  end
endmodule
