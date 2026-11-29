// A net the kernel writes and a cone reads under --sv-engine=fast: its
// kernel signal is the source of its value, so svsim never writes it back.
// svsim published its own copy after each ingress: a deposit of the
// 2-state element values over what the kernel held, which woke the
// kernel's always @* block again and changed its result.

module svsim_kpub1_dut(input logic clk, input logic i, output logic [3:0] o);
   bit signed [7:0] mem0 [0:1] = '{default: 8'sb0};
   bit [1:0] r1;
   bit [4:0] r4;
   logic [9:0] s3;
   logic [7:0] s5;
   always_ff @(posedge clk) mem0[1] <= 16'bx;          // Kernel: shared
   always_ff @(posedge clk) mem0[0] <= mem0[0];        // writes of mem0
   always @* begin                                     // Kernel (lowering)
      s3 = 10'bx;
      if ((((2'b00 + mem0[r1[0:0]]) ? 70'b1 : 33'b0) < (~1'b0))) begin
      end
      else
         s3[5:1] = r4;
   end
   always_comb s5 = mem0[1'b0] >> 2;                   // A cone reading mem0
   always @(posedge clk) r1[0:0] <= i;
   assign o = s3;
endmodule

module svsim_kpub1;
   logic clk = 0, i = 0;
   wire [3:0] o;
   svsim_kpub1_dut d(clk, i, o);
   always #5 clk = ~clk;
   initial begin
      #22 i = 1;
      #20 $display("o=%b", o);
      #20 $display("o=%b", o);
      $finish;
   end
endmodule
