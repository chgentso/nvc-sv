// Equality of vectors wider than 512 bits, which the JIT compares in a
// loop over the words of both planes; every result is also computed one
// bit at a time.  Four-state and two-state operands.

module eqchk #(parameter W = 513, parameter N = 60);
   logic [W-1:0] a, b;
   bit   [W-1:0] p, q;
   int           errors = 0, checks = 0;
   logic [63:0]  lfsr = 64'h7a3b_19c4_d2e8_0f51 + W;

   function automatic logic [63:0] next;
      lfsr = lfsr ^ (lfsr << 13);
      lfsr = lfsr ^ (lfsr >> 7);
      lfsr = lfsr ^ (lfsr << 17);
      return lfsr;
   endfunction

   function automatic int below(int n);
      logic [63:0] v;
      v = next();
      return int'(v[30:0]) % n;
   endfunction

   task automatic check(string what, logic got, logic exp);
      checks++;
      if (got !== exp) begin
         errors++;
         $display("W=%0d MISMATCH %s: %b vs %b", W, what, got, exp);
      end
   endtask

   initial begin
      for (int it = 0; it < N; it++) begin
         logic t, k;
         for (int i = 0; i < W; i++)
            a[i] = below(2);
         b = a;
         // Equal, one bit different (in any word), an x or z in either
         case (it % 5)
            1: b[below(W)] ^= 1'b1;
            2: b[W - 1] ^= 1'b1;
            3: a[below(W)] = 1'bx;
            4: b[below(W)] = 1'bz;
            default: ;
         endcase
         p = a;
         q = b;

         t = 1'b1;
         k = 1'b1;
         for (int i = 0; i < W; i++) begin
            t = t & (a[i] == b[i]);
            k = k & (a[i] === b[i]);
         end
         check("eq", a == b, t);
         check("ne", a != b, ~t);
         check("ceq", a === b, k);
         check("cne", a !== b, ~k);

         k = 1'b1;
         for (int i = 0; i < W; i++)
            k = k & (p[i] == q[i]);
         check("eq2", p == q, k);
         check("ne2", p != q, ~k);
         check("ceq2", p === q, k);
         check("cne2", p !== q, ~k);
      end
      $display("W=%0d: %0d checks, %0d errors", W, checks, errors);
   end
endmodule

module vlog_wide_inline6;
   eqchk #(.W(513))  u513();
   eqchk #(.W(1024)) u1024();
   eqchk #(.W(1500)) u1500();
   eqchk #(.W(4096), .N(20)) u4096();
endmodule
