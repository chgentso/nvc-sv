`timescale 1ns/1ns

// Clock bits through slice links (svsim_build_slclk) seen from VPI: a read
// and a value-change callback (the kernel signal, which the parent keeps
// current, the bit keeps no store), deposits, a force and release and a
// put with a delay (the bit takes back its store: svsim_slclk_off)

module svsim_slclk2_sub(input wire clk, input logic [3:0] d,
                        output logic [3:0] q = 0);
   always @(posedge clk) q <= q + d;
endmodule

module svsim_slclk2;
   logic       clk = 0;
   logic [7:0] en = 8'hff;
   logic [3:0] d = 4'h1;
   wire  [7:0] kc;
   wire  [3:0] q[8];

   assign kc = {8{clk}} & en;

   for (genvar i = 0; i < 8; i++) begin : u
      svsim_slclk2_sub s(.clk(kc[i]), .d(d + i[3:0]), .q(q[i]));
   end

   always #5 clk = ~clk;

   integer i;
   initial begin
      for (i = 0; i < 16; i = i + 1) begin
         @(negedge clk);
         #1 d = d * 4'd5 + 4'd3;
         if (i == 7)
            en = 8'h5a;
         $display("%0t q=%h %h %h %h %h %h %h %h", $time, q[0], q[1], q[2],
                  q[3], q[4], q[5], q[6], q[7]);
      end
      $finish;
   end
endmodule
