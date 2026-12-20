// Local variable flow across clock boundaries (IEEE 1800-2017 16.13.5).
module svamulticlk3;
  logic c1 = 0, c2 = 0;
  logic req = 0, ack = 0;
  logic [7:0] din = 0, dout = 0;
  int passes = 0, errs = 0;

  always #5 c1 = ~c1;
  always #7 c2 = ~c2;

  property p_mc_local;
    logic [7:0] tag;
    @(posedge c1) (req, tag = din) |=> @(posedge c2) (ack && dout == tag);
  endproperty

  assert property (p_mc_local)
    passes++;
    else errs++;

  initial begin
    req = 1; din = 8'h5a; dout = 8'h5a; ack = 1;
    #60;
    if (errs == 0 && passes >= 2)
      $display("PASSED");
    else
      $display("FAILED errs=%0d passes=%0d", errs, passes);
    $finish;
  end
endmodule
