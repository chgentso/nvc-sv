// Initial values svsim reads from the kernel signals at reset: memories
// of several element widths with declared initial values, and ports
// connected to slices of wider vectors

module svsim_rsig1_sub #(parameter W = 8)
   (input clk, input [W-1:0] a, input [3:0] i, output reg [W-1:0] q);
   reg [W-1:0] mem [0:9] = '{W'(5), {W{1'b1}}, W'(77), {(W+7)/8{8'ha5}},
                             W'(1), {W{1'bx}}, W'(3), {(W+7)/8{8'h3c}},
                             W'(1234567), {W{1'bz}}};
   always @(posedge clk) begin
      q <= mem[i] ^ a;
      mem[i] <= mem[i] + a;
   end
endmodule

module svsim_rsig1;
   reg clk = 0;
   reg [3:0] i = 0;
   reg [199:0] v = 200'h89abcdef_fedcba9876543210_13579bdf02468ace_x1z0;
   wire [4:0] q5; wire [7:0] q8; wire [12:0] q13; wire [63:0] q64;
   wire [69:0] q70; wire [99:0] q100;
   svsim_rsig1_sub #(5) u5(clk, v[7:3], i, q5);
   svsim_rsig1_sub #(8) u8(clk, v[80:73], i, q8);
   svsim_rsig1_sub #(13) u13(clk, v[63:51], i, q13);
   svsim_rsig1_sub #(64) u64(clk, v[127:64], i, q64);
   svsim_rsig1_sub #(70) u70(clk, v[130:61], i, q70);
   svsim_rsig1_sub #(100) u100(clk, v[199:100], i, q100);
   always #5 clk = ~clk;
   integer n;
   initial begin
      for (n = 0; n < 24; n = n + 1) begin
         @(negedge clk);
         $display("%0t %h %h %h %h %h %h", $time, q5, q8, q13, q64, q70, q100);
         i = (i + 3) % 10;
         if (n == 12) v = v + 200'h1111;
      end
      $finish;
   end
endmodule
