// Large memories whose kernel copy svsim gives back after reset (nothing
// in the kernel reads them): x-initialised RAMs and a zero-initialised
// one, beside a RAM the testbench reads by hierarchical name and a small
// RAM with a declared non-uniform value, which keep their kernel copies

module svsim_memrel1_ram
   (input clk, input we, input [15:0] addr, input [7:0] din,
    output [7:0] dout);
   reg [7:0] mem [0:65535];
   reg [15:0] ra;
   always @(posedge clk) begin
      if (we) mem[addr] <= din;
      ra <= addr;
   end
   assign dout = mem[ra];
endmodule

module svsim_memrel1_zram
   (input clk, input we, input [15:0] addr, input [7:0] din,
    output [7:0] dout);
   reg [7:0] mem [0:65535] = '{default: 8'h00};
   reg [15:0] ra;
   always @(posedge clk) begin
      if (we) mem[addr] <= din;
      ra <= addr;
   end
   assign dout = mem[ra];
endmodule

module svsim_memrel1_small(input clk, input [1:0] addr, output reg [7:0] q);
   reg [7:0] mem [0:3] = '{8'h11, 8'h22, 8'h33, 8'h44};
   always @(posedge clk) q <= mem[addr];
endmodule

module svsim_memrel1;
   reg clk = 0, we = 0;
   reg [15:0] addr = 0;
   reg [7:0] din = 8'h5a;
   wire [7:0] d0, d1, d2, qs;
   svsim_memrel1_ram u0(clk, we, addr, din, d0);
   svsim_memrel1_zram u1(clk, we, addr ^ 16'h00ff, din + 8'd1, d1);
   svsim_memrel1_ram u2(clk, we, addr, din, d2);
   svsim_memrel1_small us(clk, addr[1:0], qs);

   always #5 clk = ~clk;

   integer i;
   initial begin
      for (i = 0; i < 40; i = i + 1) begin
         @(negedge clk);
         $display("%0t addr=%h d0=%h d1=%h d2=%h qs=%h", $time, addr, d0, d1,
                  d2, qs);
         we = (i % 3) != 2;
         addr = (i < 20) ? addr + 16'd7 : addr - 16'd5;
         din = din * 8'd5 + 8'd3;
      end
      $display("u2.mem[7]=%h u2.mem[8]=%h", u2.mem[7], u2.mem[8]);
      $finish;
   end
endmodule
