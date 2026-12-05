`timescale 1ns/1ns

// Puts from VPI (test/vpi/vpi_svsim_dep2.c) into bits of a net that
// continuous assignments write in slices and whose bits clock flip-flops:
// a put with a delay splits the kernel signal, and svsim publishing the
// whole net must not see its other bits half updated; a release of bits
// that are not forced changes nothing, also not a deposit on other bits

module vpi_svsim_dep2_pos(input wire clk, output logic [3:0] q = 0);
   always @(posedge clk) q <= q + 1;
endmodule

module vpi_svsim_dep2_neg(input wire clk, output logic [3:0] q = 0);
   always @(negedge clk) q <= q + 1;
endmodule

module vpi_svsim_dep2;
   logic       clk = 0;
   logic [1:0] g = 2'b11;
   wire  [3:0] kc;
   wire  [3:0] qp[2], qn[2];

   for (genvar i = 0; i < 2; i++) begin : gk
      assign kc[i*2 +: 2] = {2{g[i] & clk}};
   end

   for (genvar i = 0; i < 2; i++) begin : u
      vpi_svsim_dep2_pos p(.clk(kc[i*2]), .q(qp[i]));
      vpi_svsim_dep2_neg n(.clk(kc[i*2 + 1]), .q(qn[i]));
   end

   always #5 clk = ~clk;

   initial begin
      repeat (8) begin
         @(negedge clk);
         #1 $display("%0t kc=%b p=%h%h n=%h%h", $time, kc, qp[0], qp[1],
                     qn[0], qn[1]);
      end
      $finish;
   end
endmodule
