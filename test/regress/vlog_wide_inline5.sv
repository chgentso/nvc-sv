// Part-selects, inserts and zero extension of vectors of more than 512 bits
// (a register file held as one vector), which the JIT expands inline for
// parts of at most 64 bits; every result is also computed with shifts and
// masks

module vchk #(parameter W = 1024, parameter N = 200);
   logic [W-1:0]  v, w, r, want, mask;
   logic [W+99:0] big, bigwant;
   logic [31:0]   part;
   logic [63:0]   lfsr = 64'h0123_4567_89ab_cdef + W;
   int            errors = 0, checks = 0;
   int            pos;

   function automatic logic [63:0] next;
      lfsr = lfsr ^ (lfsr << 13);
      lfsr = lfsr ^ (lfsr >> 7);
      lfsr = lfsr ^ (lfsr << 17);
      return lfsr;
   endfunction

   function automatic int below(int n);
      logic [63:0] x;
      x = next();
      return int'(x[30:0]) % n;
   endfunction

   task automatic fill(output logic [W-1:0] x);
      for (int i = 0; i < W; i++)
         x[i] = below(2);
      if (below(3) == 0)
         x[below(W)] = 1'bx;
   endtask

   task automatic check(string what, logic [W+99:0] got, logic [W+99:0] exp);
      checks++;
      if (got !== exp) begin
         errors++;
         $display("W=%0d MISMATCH %s: %h vs %h", W, what, got, exp);
      end
   endtask

   initial begin
      for (int it = 0; it < N; it++) begin
         fill(v);
         fill(w);
         part = next();
         if (it % 5 == 0)
            part[below(32)] = 1'bx;

         // Run-time position of a part-select
         pos = below(W - 32 + 1);
         check("ext32", v[pos +: 32], (v >> pos) & 32'hffff_ffff);
         pos = below(W - 1 + 1);
         check("ext1", v[pos], (v >> pos) & 1'b1);
         check("ext64c", v[W-1 -: 64], v >> (W - 64));
         check("ext32c", v[W/2 +: 32], (v >> (W / 2)) & 32'hffff_ffff);

         // Insert at a run-time position
         pos = below(W - 32 + 1);
         r = v;
         r[pos +: 32] = part;
         mask = {{(W-32){1'b0}}, 32'hffff_ffff} << pos;
         want = (v & ~mask) | ((W'(part) << pos) & mask);
         check("ins32", r, want);
         pos = below(W);
         r = v;
         r[pos] = part[0];
         mask = {{(W-1){1'b0}}, 1'b1} << pos;
         want = (v & ~mask) | ((W'(part[0]) << pos) & mask);
         check("ins1", r, want);

         // Insert at a constant position, over a word boundary
         r = v;
         r[W-1 -: 32] = part;
         want = (v & ~({{(W-32){1'b0}}, 32'hffff_ffff} << (W - 32)))
              | (W'(part) << (W - 32));
         check("ins32top", r, want);
         r = v;
         r[500 +: 40] = part;
         mask = {{(W-40){1'b0}}, 40'hff_ffff_ffff} << 500;
         want = (v & ~mask) | ((W'(part) << 500) & mask);
         check("ins40c", r, want);

         // Zero extension of a narrow and of a wide value
         big = part;
         bigwant = '0;
         for (int i = 0; i < 32; i++) bigwant[i] = part[i];
         check("zext32", big, bigwant);
         big = v;
         bigwant = '0;
         for (int i = 0; i < W; i++) bigwant[i] = v[i];
         check("zextw", big, bigwant);
         big = {v[W-1:W-70], w};
         bigwant = '0;
         for (int i = 0; i < W; i++) bigwant[i] = w[i];
         for (int i = 0; i < 70; i++) bigwant[W+i] = v[W-70+i];
         check("concat", big, bigwant);

         // Comparison of the whole vector and of a changed copy
         r = v;
         pos = below(W);
         r[pos] = ~r[pos];
         check("cne", v !== r, (v[pos] === r[pos]) ? 1'b0 : 1'b1);
         check("ceq", v === v, 1'b1);
      end
      $display("W=%0d: %0d checks, %0d errors", W, checks, errors);
   end
endmodule

module vlog_wide_inline5;
   vchk #(.W(576))  u576();
   vchk #(.W(1024)) u1024();
   vchk #(.W(1100)) u1100();
   vchk #(.W(2048), .N(60)) u2048();
endmodule
