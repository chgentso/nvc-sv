// Repeated VPI reads and writes with a visibility plan (the test runs
// with NVC_ACCESS=auto): the verdict for a signal is the same on every
// call, a hidden signal gives the same error each time, and a read
// allowed before does not allow writing a constant variable

`timescale 1ns/1ns

module vpi_access2_leaf (input logic clk, input logic [7:0] a,
                         output logic [7:0] q);
   logic [7:0] t1;
   assign t1 = a + 8'd1;
   always_ff @(posedge clk) q <= t1;
endmodule

module vpi_access2;
   logic       clk = 0;
   logic [7:0] k = 8'd5;            // Never written: a constant variable
   logic [7:0] r = 8'd1, dout, y;

   vpi_access2_leaf u0 (.clk, .a(r), .q(dout));

   assign y = k + 8'd1;

   always #5 clk = ~clk;

   always @(posedge clk) r <= r + 8'd1;

   initial begin
      #40 $display("k=%0d y=%0d dout=%0d r=%0d", k, y, dout, r);
      #20 $display("r=%0d", r);
      $finish;
   end
endmodule
