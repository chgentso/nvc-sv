// Test that signals driven by continuous assignments inside an RTL island
// are published when observed only by a covergroup or local class method.

module dut (
   input logic clk
);
   logic [3:0] a;
   int         cyc = 0;

   always @(posedge clk)
      cyc <= cyc + 1;

   assign a = cyc[3:0];

   covergroup cg @(posedge clk);
      coverpoint a;
   endgroup

   cg inst = new;

   class reader;
      function logic [3:0] peek();
         return a;
      endfunction
   endclass

   reader r = new;

   always @(negedge clk) begin
      if (cyc == 5) begin
         if (r.peek() !== 4'd5) begin
            $display("FAILED: peek=%0d exp=5", r.peek());
            $fatal;
         end
         if (inst.a.get_inst_coverage() < 31.2 || inst.a.get_inst_coverage() > 31.3) begin
            $display("FAILED: cov=%0.2f exp=31.25", inst.a.get_inst_coverage());
            $fatal;
         end
         $display("PASSED");
         $finish;
      end
   end
endmodule

module svcov_island1;
   logic clk = 0;
   dut u_dut (.clk(clk));
   always #5 clk = ~clk;
endmodule
