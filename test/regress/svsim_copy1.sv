// Continuous assignments of a whole net to a whole net (SVSIM_CF_COPY):
// the svsim runtime makes the copy itself when the source changes, for
// clock copies through a chain of cells, a copy read by combinational
// logic, wide and 2-state copies, and a copy a kernel process waits on or
// that is forced

module svsim_copy1_icg(input clk_in, input en, output clk_out,
                       output en_out);
   assign clk_out = clk_in;
   assign en_out = en;
endmodule

module svsim_copy1_reg(input clk, input [7:0] d, output reg [7:0] q = 8'h00);
   always @(posedge clk) q <= d;
endmodule

module svsim_copy1_wide(input [99:0] a, output [99:0] y);
   assign y = a;
endmodule

module svsim_copy1_two(input bit [7:0] a, output bit [7:0] y);
   assign y = a;
endmodule

module svsim_copy1;
   reg clk = 0, en = 0;
   reg [7:0] d = 8'h01;
   reg [99:0] w = 100'h1;
   bit [7:0] b = 8'h3;
   wire gclk1, gclk2, gclk3, en1, en2, en3;
   wire [7:0] q1, q2, q3, s;
   wire [99:0] wy;
   bit [7:0] by;

   svsim_copy1_icg u1(.clk_in(clk), .en(en), .clk_out(gclk1), .en_out(en1));
   svsim_copy1_icg u2(.clk_in(gclk1), .en(en1), .clk_out(gclk2),
                      .en_out(en2));
   svsim_copy1_icg u3(.clk_in(gclk2), .en(en2), .clk_out(gclk3),
                      .en_out(en3));
   svsim_copy1_reg r1(.clk(gclk1), .d(d), .q(q1));
   svsim_copy1_reg r2(.clk(gclk3), .d(q1 ^ s), .q(q2));
   svsim_copy1_reg r3(.clk(clk), .d(q2 + 8'd1), .q(q3));
   svsim_copy1_wide uw(.a(w), .y(wy));
   svsim_copy1_two ub(.a(b), .y(by));

   assign s = {8{en3}} ^ q3;

   always #5 clk = ~clk;

   always @(posedge gclk3)
      $display("%0t gclk3 q1=%h q2=%h q3=%h s=%h", $time, q1, q2, q3, s);

   integer i;
   initial begin
      for (i = 0; i < 24; i = i + 1) begin
         @(negedge clk);
         d = d * 8'd3 + 8'd1;
         w = {w[98:0], w[99] ^ w[63]};
         b = b + 8'd5;
         if (i % 4 == 1)
            en = ~en;
         $display("%0t d=%h q1=%h q2=%h q3=%h s=%h en3=%b wy=%h by=%h",
                  $time, d, q1, q2, q3, s, en3, wy, by);
         if (i == 18)
            force u3.clk_out = 1'b0;
      end
      $finish;
   end
endmodule
