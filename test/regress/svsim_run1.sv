// Runs of combinational cones evaluated in one chunk call (SVSIM_MODE_RUN)
module svsim_run1_st(input [7:0] a, input [7:0] k, output [7:0] y,
                     output [7:0] m, output reg [7:0] t);
   wire [7:0] s1 = a + 8'd1;
   // Not woken by a change of a: gaps in the runs from s1 to s2
   wire [7:0] g1 = k ^ 8'h11;
   wire [7:0] g2 = g1 + 8'h22;
   wire [7:0] g3 = k - 8'h33;
   wire [7:0] g4 = k | 8'h44;
   wire [7:0] g5 = g3 & g4;
   wire [7:0] g6 = g5 ^ g2;
   wire [7:0] s2 = s1 * 8'd3;
   assign m = s2 - k;
   wire [7:0] s3 = s2 ^ {s2[3:0], s2[7:4]};
   assign y = s3 + g1 + g6;
   always @* t = s3 & k;
endmodule

module svsim_run1;
   reg [7:0] x = 8'h01, k = 8'h5a;
   wire [7:0] y1, m1, y2, m2, t1, t2;
   // u2 reads outputs of u1: the level order interleaves the instances
   svsim_run1_st u1(.a(x), .k(k), .y(y1), .m(m1), .t(t1));
   svsim_run1_st u2(.a(m1), .k(y1 ^ t1), .y(y2), .m(m2), .t(t2));

   integer i;
   initial begin
      for (i = 0; i < 40; i = i + 1) begin
         #1;
         $display("%0t x=%h k=%h y1=%h m1=%h t1=%h y2=%h m2=%h t2=%h",
                  $time, x, k, y1, m1, t1, y2, m2, t2);
         x = {x[6:0], x[7] ^ x[5] ^ x[4] ^ x[3]};
         if (i % 3 == 0)
            k = k + 8'h17;
      end
      $finish;
   end
endmodule
