// --2state=islands: continuous assignments of a generate block that the RTL
// islands leave to the kernel (their output is read by a monitor) are
// two-state like the cones of the SV engine
// (vlog_2state_isl3.sh): x and z inputs read as 0

module v2g_dut (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  logic [3:0] r0;
  logic [3:0] r2;       // Never written
  wire [3:0] s2;
  for (genvar g0 = 0; g0 < 4; g0++) begin : gf0
    assign s2[g0] = r2[g0] | r0[g0] | i0[g0];
  end
  always_ff @(posedge clk) r0 <= s2;
  assign o0 = r0;
  always @(s2) $display("s2=%b t=%0t", s2, $time);
  always @(r0) $display("r0=%b t=%0t", r0, $time);
endmodule

module vlog_2state_isl3;
  logic clk;
  logic [3:0] i0;
  wire [3:0] o0;
  v2g_dut u(.clk(clk), .i0(i0), .o0(o0));
  initial begin #1 clk = 0; #9 clk = 1; forever #10 clk = ~clk; end
  initial begin
    #2 i0 = 4'h0;
    #20 i0 = 4'h3;
    #20 i0 = 4'bz1x0;
    #20 $display("o0=%b", o0);
    $finish;
  end
endmodule
