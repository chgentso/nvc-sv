// Late access by name to signals that --access=auto hides (the test runs
// with NVC_ACCESS=auto): the handle is returned, reading, writing and
// value-change callbacks fail with the "not visible" error; visible
// signals (read by procedural code, hierarchical references) work as
// before

`timescale 1ns/1ns

module vpi_access1_leaf (input logic clk, input logic [7:0] a,
                         output logic [7:0] q);
   logic [7:0] t1, t2;
   assign t1 = a + 8'd1;
   always_comb t2 = t1 ^ 8'h0f;
   always_ff @(posedge clk) q <= t2;
endmodule

module vpi_access1;
   logic       clk = 0;
   logic [7:0] din = 8'd3, w, dout, out;

   vpi_access1_leaf u0 (.clk, .a(din), .q(w));
   vpi_access1_leaf u1 (.clk, .a(w), .q(dout));

   assign out = dout;

   always #5 clk = ~clk;

   initial begin
      #20 $display("u1.t2=%0d din=%0d", u1.t2, din);
      #20 $display("dout=%0d", dout);
      $finish;
   end
endmodule
