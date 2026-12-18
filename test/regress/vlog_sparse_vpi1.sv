`timescale 1ns/1ns

module vlog_sparse_vpi1;
   localparam int MEM_SIZE = (1 << 27);
   localparam int BMEM_SIZE = (1 << 26);
   localparam longint HUGE_MAX = 64'd2147483663; // 2^31 + 16 elements

   logic [31:0] mem [0 : MEM_SIZE - 1];
   bit [63:0]   bmem [0 : BMEM_SIZE - 1];
   logic [7:0]  huge [0 : HUGE_MAX];

   initial begin
      mem[0]    = 32'h1122_3344;
      mem[1024] = 32'hdead_beef;
      bmem[0]   = 64'h0123_4567_89ab_cdef;
      huge[2]   = 8'h5a;

      #10;

      if (mem[3] !== 32'hcafe_babe) begin
         $display("FAIL: mem[3]=%h", mem[3]);
         $finish(1);
      end
      if (mem[5] !== 32'h55aa_1234) begin
         $display("FAIL: mem[5]=%h", mem[5]);
         $finish(1);
      end
      if (mem[50000] !== 32'hxxxx_xxxx) begin
         $display("FAIL: mem[50000]=%h", mem[50000]);
         $finish(1);
      end
      if (bmem[2] !== 64'hfedc_ba98_7654_3210) begin
         $display("FAIL: bmem[2]=%h", bmem[2]);
         $finish(1);
      end
      if (bmem[50000] !== 64'h0) begin
         $display("FAIL: bmem[50000]=%h", bmem[50000]);
         $finish(1);
      end
      if (huge[1] !== 8'ha5) begin
         $display("FAIL: huge[1]=%h", huge[1]);
         $finish(1);
      end

      #5;
      $finish;
   end
endmodule
