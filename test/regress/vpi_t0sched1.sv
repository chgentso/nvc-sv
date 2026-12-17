// Puts with a zero delay made before the time-zero processes start
// (test/vpi/vpi_t0sched1.c)

`timescale 1ns/1ns

module vpi_t0sched1;
   wire       clk;        // Driven from VPI only, as a top-level port
   wire       d, e, f;
   reg  [3:0] r = 4'd5;
   wire [3:0] o;
   logic [3:0] c;
   reg        q = 0;
   integer    n = 0, nd = 0, nf = 0;

   assign o = r + 1;
   always_comb c = r ^ 4'hf;

   always @(posedge clk) begin
      q <= 1;
      n = n + 1;
   end

   always @(d) nd = nd + 1;
   always @(f) nf = nf + 1;

   initial #1 $display("1: q=%b n=%0d clk=%b d=%b nd=%0d e=%b f=%b nf=%0d",
                       q, n, clk, d, nd, e, f, nf);
endmodule
