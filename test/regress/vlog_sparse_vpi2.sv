`timescale 1ns/1ns

module vlog_sparse_vpi2;
   logic [7:0]   m2d  [0:1023][0:65535];
   logic [127:0] w128 [0:(1<<21)-1];
   bit   [255:0] b256 [0:(1<<20)-1];
   real          rmem [0:(1<<22)-1];

   initial begin
      m2d[5][100]  = 8'h3c;
      w128[1]      = 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210;
      b256[2]      = {4{64'h1122_3344_5566_7788}};
      rmem[3]      = 2.75;

      #10;

      if (m2d[7][200] !== 8'ha5) begin
         $display("FAIL m2d[7][200]=%h", m2d[7][200]);
         $finish(1);
      end
      if (w128[4] !== 128'hcafe_babe_dead_beef_0011_2233_4455_6677) begin
         $display("FAIL w128[4]=%h", w128[4]);
         $finish(1);
      end
      if (b256[5] !== 256'h0f0e0d0c0b0a0908_1716151413121110_2726252423222120_3736353433323130) begin
         $display("FAIL b256[5]=%h", b256[5]);
         $finish(1);
      end
      if (rmem[6] != -12.5) begin
         $display("FAIL rmem[6]=%f", rmem[6]);
         $finish(1);
      end

      #5;
      $finish;
   end
endmodule
