`timescale 1ns/1ns

// Deposits with a delay from VPI into nets that flip-flops of an svsim
// body write: they take effect when the deposit matures and are read
// back through VPI and by the body

module vpi_svsim_dep1_sub (input logic clk, input logic en,
                           output logic [7:0] q);
   logic [7:0] arr [7:4];
   logic [7:0] r;

   always_ff @(posedge clk) begin
      if (en) begin
         arr[4] <= 0;
         r <= 0;
      end
   end

   assign q = r ^ arr[5];
endmodule

module vpi_svsim_dep1;
   logic clk = 0, en = 0;
   wire [7:0] q;

   vpi_svsim_dep1_sub u (.clk(clk), .en(en), .q(q));

   always #5 clk = ~clk;

   initial #20 $finish;
endmodule
