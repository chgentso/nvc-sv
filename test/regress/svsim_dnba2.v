// A kernel process waits on variables that svsim updates with delayed
// non-blocking assignments: each update that changes a variable is an
// event, also when a later update of the same time step restores the old
// value.  The output equals --rtl-islands=off.
`timescale 1ns/1ps

module svsim_dnba2_reg (input clk, input [1:0] a, input d, output [3:0] q);
  reg [3:0] r = 4'b0000;
  assign q = r;
  always @(posedge clk) begin
    r[a] <= #2 d;
    r[1] <= #2 ~d;      // Restores bit 1 when a == 1
    r[3] <= #1 d;
    r[3] <= #1 1'b0;    // Back to 0 in the same step
  end
endmodule

module svsim_dnba2;
  reg clk = 0, d = 0;
  reg [1:0] a = 0;
  wire [3:0] q;

  svsim_dnba2_reg u (clk, a, d, q);

  always #5 clk = ~clk;

  always @(u.r) $display("%t r=%b", $realtime, u.r);
  always @(u.r[3]) $display("%t r3=%b", $realtime, u.r[3]);

  integer i;
  initial begin
    for (i = 0; i < 16; i = i + 1) begin
      @(negedge clk);
      a = i % 4;
      d = (i / 4) % 2;
    end
    $finish;
  end
endmodule
