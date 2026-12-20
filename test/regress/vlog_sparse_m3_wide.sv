`timescale 1ns/1ns

module vlog_sparse_m3_wide;
`ifdef SMALL
   localparam int N128 = 16;
   localparam int N256 = 16;
   localparam int N512 = 16;
   localparam int NST  = 16;
`else
   localparam int N128 = (1 << 21);
   localparam int N256 = (1 << 20);
   localparam int N512 = (1 << 19);
   localparam int NST  = (1 << 20);
`endif

   typedef struct packed {
      logic [63:0]  tag;
      logic [191:0] data;
   } entry_t;

   logic [127:0] w128 [0:N128-1];
   bit   [255:0] b256 [0:N256-1];
   logic [511:0] w512 [0:N512-1];
   entry_t       st   [0:NST-1];

   integer errs = 0;

   initial begin
      // Untouched reads return defaults without allocating
      if (w128[0] !== {128{1'bx}} || w128[N128-1] !== {128{1'bx}}) begin
         $display("FAIL w128 untouched");
         errs = errs + 1;
      end
      if (b256[0] !== 256'h0 || b256[N256-1] !== 256'h0) begin
         $display("FAIL b256 untouched");
         errs = errs + 1;
      end
      if (w512[0] !== {512{1'bx}} || w512[N512-1] !== {512{1'bx}}) begin
         $display("FAIL w512 untouched");
         errs = errs + 1;
      end
      if (st[0] !== {256{1'bx}}) begin
         $display("FAIL st untouched");
         errs = errs + 1;
      end

      // Whole writes & cross-64-bit-word part-select writes
      w128[0] = 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210;
      w128[0][79:48] = 32'haaaa_5555;
      w128[1] = 128'h1111_2222_3333_4444_5555_6666_7777_8888;
      w128[1][127:64] <= 64'hcafe_babe_dead_beef;
      w128[N128-1] <= 128'hdead_beef_0000_1111_2222_3333_4444_5555;

      b256[0] = {64'h1111_1111_1111_1111, 64'h2222_2222_2222_2222,
                 64'h3333_3333_3333_3333, 64'h4444_4444_4444_4444};
      b256[0] += 256'h1;
      b256[N256-1] <= {4{64'ha5a5_5a5a_0123_4567}};

      w512[0] = {8{64'h0f0e_0d0c_0b0a_0908}};
      w512[0][300:250] = 51'h7_ffff_aaaa_5555;

      st[0].tag  = 64'h0102_0304_0506_0708;
      st[0].data = {3{64'h9988_7766_5544_3322}};

      // Out-of-range / X writes ignored
      w128[-1] = 128'hffff_ffff_ffff_ffff_ffff_ffff_ffff_ffff;
      w128[N128] = 128'hffff_ffff_ffff_ffff_ffff_ffff_ffff_ffff;
      w128['x] = 128'hffff_ffff_ffff_ffff_ffff_ffff_ffff_ffff;

      #1;

      if (w128[0] !== 128'h0123_4567_89ab_aaaa_5555_ba98_7654_3210) begin
         $display("FAIL w128[0]: %h", w128[0]);
         errs = errs + 1;
      end
      if (w128[1] !== 128'hcafe_babe_dead_beef_5555_6666_7777_8888) begin
         $display("FAIL w128[1] nba ps: %h", w128[1]);
         errs = errs + 1;
      end
      if (w128[N128-1] !== 128'hdead_beef_0000_1111_2222_3333_4444_5555) begin
         $display("FAIL w128[last] nba: %h", w128[N128-1]);
         errs = errs + 1;
      end
      if (w128[2] !== {128{1'bx}}) begin
         $display("FAIL w128[2] sibling: %h", w128[2]);
         errs = errs + 1;
      end
      if (b256[0] !== {64'h1111_1111_1111_1111, 64'h2222_2222_2222_2222,
                       64'h3333_3333_3333_3333, 64'h4444_4444_4444_4445}) begin
         $display("FAIL b256[0]: %h", b256[0]);
         errs = errs + 1;
      end
      if (b256[N256-1] !== {4{64'ha5a5_5a5a_0123_4567}}) begin
         $display("FAIL b256[last]: %h", b256[N256-1]);
         errs = errs + 1;
      end
      if (w512[0][300:250] !== 51'h7_ffff_aaaa_5555
          || w512[0][63:0] !== 64'h0f0e_0d0c_0b0a_0908) begin
         $display("FAIL w512[0]: %h", w512[0]);
         errs = errs + 1;
      end
      if (st[0].tag !== 64'h0102_0304_0506_0708
          || st[0].data !== {3{64'h9988_7766_5544_3322}}) begin
         $display("FAIL st[0]: tag=%h data=%h", st[0].tag, st[0].data);
         errs = errs + 1;
      end
      if (w128[-1] !== {128{1'bx}} || w128[N128] !== {128{1'bx}}) begin
         $display("FAIL w128 oor read");
         errs = errs + 1;
      end

      // $readmemh / $writememh round-trip on 128-bit 4-state and 256-bit 2-state
      $readmemh("w128.hex", w128, 4, 5);
      $readmemh("b256.hex", b256, 2, 3);
      if (w128[4] !== 128'h00112233445566778899aabbccddeeff
          || w128[5] !== 128'hffeeddccbbaa99887766554433221100) begin
         $display("FAIL w128 readmemh: %h %h", w128[4], w128[5]);
         errs = errs + 1;
      end
      if (b256[2] !== 256'h0123456789abcdef_fedcba9876543210_1122334455667788_99aabbccddeeff00
          || b256[3] !== 256'haaaa5555bbbb6666_cccc7777dddd8888_eeee9999ffff0000_123456789abcdef0) begin
         $display("FAIL b256 readmemh: %h %h", b256[2], b256[3]);
         errs = errs + 1;
      end
      $writememh("w128_out.hex", w128, 4, 6);
      $writememh("b256_out.hex", b256, 2, 4);

      if (errs == 0)
         $display("PASSED");
      else
         $finish(1);
   end
endmodule
