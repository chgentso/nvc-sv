// Large memories read and written late by system tasks ($writememh,
// $readmemh): an x-initialised RAM svsim owns, whose kernel copy is given
// back after reset and refilled with its initial value when the tasks
// reach it, beside a zero-initialised RAM and a RAM with non-uniform
// declared initial values (their declared value is a second writer: the
// flip-flops stay in the kernel and the memories keep their kernel copies)

module svsim_memrel2_ram
   (input clk, input we, input [15:0] wa, ra, input [7:0] d,
    output [7:0] q);
   reg [7:0] mem [0:4095];
   reg [15:0] rr;
   always @(posedge clk) begin
      if (we) mem[wa] <= d;
      rr <= ra;
   end
   assign q = mem[rr];
endmodule

module svsim_memrel2_zram
   (input clk, input we, input [15:0] wa, ra, input [7:0] d,
    output [7:0] q);
   reg [7:0] mem [0:4095] = '{default: 8'h00};
   reg [15:0] rr;
   always @(posedge clk) begin
      if (we) mem[wa] <= d;
      rr <= ra;
   end
   assign q = mem[rr];
endmodule

module svsim_memrel2_iram
   (input clk, input we, input [15:0] wa, ra, input [7:0] d,
    output [7:0] q);
   reg [7:0] mem [0:4095] = '{1: 8'h5a, 2: 8'h6b, 29: 8'h7c, 3000: 8'h8d,
                               default: 8'hxx};
   reg [15:0] rr;
   always @(posedge clk) begin
      if (we) mem[wa] <= d;
      rr <= ra;
   end
   assign q = mem[rr];
endmodule

module svsim_memrel2;
   reg clk = 0, we = 0;
   reg [15:0] wa = 0, ra = 0;
   reg [7:0] d = 8'h11;
   wire [7:0] q0, q1, q2;
   svsim_memrel2_ram  u0(clk, we, wa, ra, d, q0);
   svsim_memrel2_zram u1(clk, we, wa, ra, d, q1);
   svsim_memrel2_iram u2(clk, we, wa, ra, d, q2);

   always #5 clk = ~clk;

   integer i;
   initial begin
      for (i = 0; i < 40; i = i + 1) begin
         @(negedge clk);
         $display("%0t ra=%0d q0=%h q1=%h q2=%h", $time, ra, q0, q1, q2);
         we = i > 4 && i < 20;
         wa = i * 3;
         d = d * 8'd5 + 8'd3;
         ra = i == 30 ? 16'd3000 : i;
         if (i == 24) begin
            $writememh("u0.hex", u0.mem, 0, 63);
            $writememh("u1.hex", u1.mem, 0, 63);
            $writememh("u2.hex", u2.mem, 0, 63);
            $writememh("u2b.hex", u2.mem, 2998, 3001);
         end
         if (i == 26) begin
            $readmemh("in.hex", u0.mem, 7, 8);
            $readmemh("in.hex", u1.mem, 9, 10);
            $readmemh("in.hex", u2.mem, 11, 12);
         end
      end
      $finish;
   end
endmodule
