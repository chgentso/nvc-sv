`timescale 1ns/1ns

// One-bit ports of the elements of an array of instances (a generate
// loop) connected to bits of wider nets (test/vpi/vpi_portbit1.c): each
// port is collapsed into its bit of the net, and its VPI handle reads,
// writes and watches that bit, not the first one.  Forces, releases and
// puts with and without a delay on single clock bits give the same
// flip-flop results in every engine.

module vpi_portbit1_sub(input wire clk, input logic [3:0] d,
                        output logic [3:0] q = 0);
   always @(posedge clk) q <= q + d;
endmodule

module vpi_portbit1;
   logic        clk = 0;
   logic [7:0]  en = 8'hff;
   logic [31:0] dd = 32'h76543210;
   wire  [7:0]  kc;
   wire  [3:0]  q[8];

   assign kc = {8{clk}} & en;

   for (genvar i = 0; i < 8; i++) begin : u
      vpi_portbit1_sub s(.clk(kc[i]), .d(dd[i*4 +: 4]), .q(q[i]));
   end

   always #5 clk = ~clk;

   integer i;
   initial begin
      for (i = 0; i < 12; i = i + 1) begin
         @(negedge clk);
         #1 $display("%0t q=%h %h %h %h %h %h %h %h", $time, q[0], q[1],
                     q[2], q[3], q[4], q[5], q[6], q[7]);
         if (i == 1)
            en = 8'h7d;
      end
      $finish;
   end
endmodule
