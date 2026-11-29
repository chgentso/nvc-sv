// Run-time positions, parts wider than 64 bits and wide results of
// part-selects of vectors wider than 64 bits, which the JIT expands inline
// up to 512 bits; every result is also computed with shifts and masks

module vlog_wide_inline2;
   logic [64:0]  a65;
   logic [128:0] a129;
   logic [264:0] a265;
   logic [511:0] a512;
   bit   [199:0] t200;
   logic [511:0] m512;
   int           errors = 0;
   int           n = 0;
   logic [63:0]  lfsr = 64'h1234_5678_9abc_def1;

   function automatic logic [63:0] next;
      lfsr = {lfsr[62:0], lfsr[63] ^ lfsr[61] ^ lfsr[60] ^ lfsr[58]};
      lfsr = lfsr ^ (lfsr >> 7) ^ (lfsr << 11);
      return lfsr;
   endfunction

   // A random number below N
   function automatic int below(int n);
      logic [63:0] v;
      v = next();
      return int'(v[30:0]) % n;
   endfunction

   task check(string what, logic [511:0] got, logic [511:0] want);
      n++;
      if (got !== want) begin
         errors++;
         $display("MISMATCH %s: %h vs %h", what, got, want);
      end
   endtask

   // Four-state random data: some bits are x
   function automatic logic [511:0] rnd(int w);
      logic [511:0] r;
      for (int i = 0; i < 8; i++)
         r[i*64 +: 64] = next();
      for (int i = 0; i < 4; i++)
         if (below(16) == 0)
            r[below(w)] = 1'bx;
      return r;
   endfunction

   initial begin
      logic [511:0] r;
      logic [511:0] mask, want, got;
      int pos;
      for (int it = 0; it < 300; it++) begin
         r = rnd(512);
         a265 = r[264:0];
         a129 = r[128:0];
         a65 = r[64:0];
         a512 = r;
         t200 = r[199:0];

         // Part-select at a run-time position: at most 64 bits
         pos = below(265 - 20 + 1);
         got = a265[pos +: 20];
         want = (a265 >> pos) & ((512'b1 << 20) - 1);
         check("ext20", got, want);
         pos = below(129 - 37 + 1);
         got = a129[pos +: 37];
         want = (a129 >> pos) & ((512'b1 << 37) - 1);
         check("ext37", got, want);
         pos = below(65 - 1 + 1);
         got = a65[pos];
         want = (a65 >> pos) & 1;
         check("ext1", got, want);
         pos = below(512 - 64 + 1);
         got = a512[pos +: 64];
         want = (a512 >> pos) & ((512'b1 << 64) - 1);
         check("ext64", got, want);

         // Wider than 64 bits, at a constant and at a run-time position
         got = a512[300 -: 150];
         want = (a512 >> 151) & ((512'b1 << 150) - 1);
         check("ext150c", got, want);
         pos = below(265 - 130 + 1);
         got = a265[pos +: 130];
         want = (a265 >> pos) & ((512'b1 << 130) - 1);
         check("ext130", got, want);
         pos = below(200 - 128 + 1);
         got = t200[pos +: 128];
         want = (t200 >> pos) & ((512'b1 << 128) - 1);
         check("ext128", got, want);

         // Insert of at most 64 bits at a run-time position
         r = rnd(64);
         pos = below(265 - 33 + 1);
         got = a265;
         got[pos +: 33] = r[32:0];
         mask = ((512'b1 << 33) - 1) << pos;
         want = (a265 & ~mask) | ((r[32:0] << pos) & mask);
         check("ins33", got[264:0], want[264:0]);
         pos = below(129 - 64 + 1);
         got = a129;
         got[pos +: 64] = r[63:0];
         mask = ((512'b1 << 64) - 1) << pos;
         want = (a129 & ~mask) | ((r[63:0] << pos) & mask);
         check("ins64", got[128:0], want[128:0]);
         pos = below(65);
         got = a65;
         got[pos] = r[0];
         mask = 512'b1 << pos;
         want = (a65 & ~mask) | ((r[0] << pos) & mask);
         check("ins1", got[64:0], want[64:0]);
         pos = below(512 - 7 + 1);
         got = a512;
         got[pos +: 7] = r[6:0];
         mask = ((512'b1 << 7) - 1) << pos;
         want = (a512 & ~mask) | ((r[6:0] << pos) & mask);
         check("ins7", got, want);

         // Insert of more than 64 bits at a constant position
         r = rnd(512);
         got = a512;
         got[400 -: 100] = r[99:0];
         mask = ((512'b1 << 100) - 1) << 301;
         want = (a512 & ~mask) | ((r[99:0] << 301) & mask);
         check("ins100c", got, want);
         got = a265;
         got[200 -: 130] = r[129:0];
         mask = ((512'b1 << 130) - 1) << 71;
         want = (a265 & ~mask) | ((r[129:0] << 71) & mask);
         check("ins130c", got[264:0], want[264:0]);
         got = a129;
         got[128:0] = r[128:0];
         check("ins129c", got[128:0], r[128:0]);
         got = a265;
         got[264 -: 65] = r[64:0];
         check("ins65top", got[264:200], r[64:0]);
         check("ins65rest", got[199:0], a265[199:0]);
      end

      // Unknown bits of both kinds are copied as they are
      a265 = {200'hz, 65'bx};
      a265[130 +: 20] = 20'bzzxx_1010_zx10_zx10_zxzx;
      $display("%h", a265);
      a512 = {8{64'hz0x1z0x1z0x1z0x1}};
      $display("%h %h", a512[300 -: 150], a512[17 +: 100]);
      $display("%0d checks, %0d errors", n, errors);
   end
endmodule
