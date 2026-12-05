// Flip-flops whose register a procedural assign holds while a global
// reset is active (read through a hierarchical reference into a port-less
// module), forced and released from the testbench too: svsim runs the
// flip-flops and blocks their stores while a hold is active; the output
// equals --rtl-islands=off.
module svsim_hold1_gsr;
  wire GSR;
  reg gsr_r;
  assign (strong1, weak0) GSR = gsr_r;
  initial begin
    gsr_r = 1'b1;
    #23 gsr_r = 1'b0;
    #100 gsr_r = 1'b1;     // A second pulse
    #20 gsr_r = 1'b0;
  end
endmodule

module svsim_hold1_ff #(parameter [0:0] INIT = 1'b0)
  (output q, input c, ce, d);
  reg q_r;
  tri0 gsr = svsim_hold1_gsr.GSR;
  assign q = q_r;

  always @(gsr)
    if (gsr)
      assign q_r = INIT;
    else
      deassign q_r;

  always @(posedge c)
    if (ce)
      q_r <= d;
endmodule

module svsim_hold1;
  reg clk = 0, ce = 0;
  reg [3:0] d = 4'b0000;
  wire [3:0] q;
  integer i;

  svsim_hold1_gsr svsim_hold1_gsr ();
  svsim_hold1_ff #(1'b0) u0 (q[0], clk, ce, d[0]);
  svsim_hold1_ff #(1'b1) u1 (q[1], clk, ce, d[1]);
  svsim_hold1_ff #(1'b0) u2 (q[2], clk, ce, d[2]);
  svsim_hold1_ff #(1'b1) u3 (q[3], clk, ce, d[3]);

  always #5 clk = ~clk;

  always @(q) $display("%0t q=%b", $time, q);

  initial begin
    #2 ce = 1;
    for (i = 0; i < 30; i = i + 1) begin
      #10 d = i * 11;
      if (i == 9) force u2.q_r = 1'b1;
      if (i == 14) release u2.q_r;
      if (i == 20) ce = 0;
      if (i == 23) ce = 1;
    end
    #10 $finish;
  end
endmodule
