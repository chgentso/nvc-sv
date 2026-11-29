// A forced clock net that its combinational writer keeps storing: the
// flip-flops it clocks see the edges of the forced value, which it takes
// back after each store, not those of the values stored

module sf2_cell(input clk_in, output clk_out);
   assign clk_out = ~clk_in;
endmodule

module sf2_reg(input clk, input [7:0] d, output reg [7:0] q = 8'h00);
   always @(posedge clk) q <= d;
endmodule

module svsim_force2;
   reg clk = 0;
   reg [7:0] d = 8'h01;
   wire gclk;
   wire [7:0] q;
   sf2_cell u(.clk_in(clk), .clk_out(gclk));
   sf2_reg r(.clk(gclk), .d(d), .q(q));

   always #5 clk = ~clk;

   integer i;
   initial begin
      for (i = 0; i < 12; i = i + 1) begin
         @(posedge clk);
         d = d + 8'd3;
         $display("%0t d=%h q=%h", $time, d, q);
         if (i == 4)
            force u.clk_out = 1'b0;
      end
      $finish;
   end
endmodule
