// Marks of --sv-engine=fast through the per-instance mark tables: nets
// with readers in one or several words of the dirty set, a gated clock,
// and a net that becomes forced while the simulation runs
module svsim_mark1_m(input clk, input en, input [7:0] a, b, c,
                     output reg [7:0] q, output [7:0] z);
   wire [7:0] y = a & b;
   assign z = y ^ c;
   wire [7:0] w1 = y + 8'd1, w2 = y + 8'd2, w3 = z - 8'd3;
   wire gclk = clk & en;
   always @(posedge gclk)
      q <= w1 ^ w2 ^ w3;
endmodule

module svsim_mark1;
   reg clk = 0, en = 1;
   reg [7:0] a = 8'h0f, b = 8'h3c, c = 8'h55;
   wire [7:0] q, z;
   svsim_mark1_m u(.clk(clk), .en(en), .a(a), .b(b), .c(c), .q(q), .z(z));

   always #5 clk = ~clk;

   initial begin
      repeat (12) begin
         @(negedge clk);
         $display("%0t q=%h z=%h", $time, q, z);
         a = a + 8'h13;
         b = b ^ 8'h21;
         if ($time == 35) en = 0;
         if ($time == 65) en = 1;
         if ($time == 45) force u.y = 8'ha5;
         if ($time == 85) release u.y;
      end
      $finish;
   end
endmodule
