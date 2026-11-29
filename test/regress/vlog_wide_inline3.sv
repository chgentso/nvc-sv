// Extension, bitwise operations, reductions, truth tests and conditional
// expressions of vectors wider than 64 bits, which the JIT expands inline up
// to 512 bits; every result is also computed one bit at a time

module wchk #(parameter W = 65, parameter N = 100);
   logic [W-1:0]    a, b, r, want;
   logic [W+70:0]   zx, zxwant;
   logic signed [W-1:0] sa;
   logic signed [W+70:0] sx, sxwant;
   logic [31:0]     narrow;
   logic [W+3:0]    big;
   logic            c, t1, t2;
   int              errors = 0, checks = 0;
   logic [63:0]     lfsr = 64'h9e37_79b9_7f4a_7c15 + W;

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

   // Random value, some bits unknown or high impedance
   task automatic fill(output logic [W-1:0] v, input int mode);
      for (int i = 0; i < W; i++)
         v[i] = below(2);
      if (mode == 1)
         for (int i = 0; i < 3; i++)
            v[below(W)] = 1'bx;
      else if (mode == 2)
         v[below(W)] = 1'bz;
      else if (mode == 3)
         v = '0;
      else if (mode == 4)
         v = '1;
   endtask

   task automatic check(string what, logic [511:0] got, logic [511:0] exp);
      checks++;
      if (got !== exp) begin
         errors++;
         $display("W=%0d MISMATCH %s: %h vs %h", W, what, got, exp);
      end
   endtask

   task automatic check1(string what, logic got, logic exp);
      checks++;
      if (got !== exp) begin
         errors++;
         $display("W=%0d MISMATCH %s: %b vs %b", W, what, got, exp);
      end
   endtask

   initial begin
      for (int it = 0; it < N; it++) begin
         fill(a, it % 5);
         fill(b, (it / 5) % 5);

         // Bitwise operations
         for (int i = 0; i < W; i++) want[i] = a[i] & b[i];
         r = a & b;
         check("and", r, want);
         for (int i = 0; i < W; i++) want[i] = a[i] | b[i];
         r = a | b;
         check("or", r, want);
         for (int i = 0; i < W; i++) want[i] = a[i] ^ b[i];
         r = a ^ b;
         check("xor", r, want);
         for (int i = 0; i < W; i++) want[i] = ~(a[i] ^ b[i]);
         r = a ~^ b;
         check("xnor", r, want);
         for (int i = 0; i < W; i++) want[i] = ~a[i];
         r = ~a;
         check("not", r, want);

         // Reductions
         t1 = 1'b1;
         for (int i = 0; i < W; i++) t1 = t1 & a[i];
         check1("rand", &a, t1);
         t2 = ~t1;
         check1("rnand", ~&a, t2);
         t1 = 1'b0;
         for (int i = 0; i < W; i++) t1 = t1 | a[i];
         check1("ror", |a, t1);
         t2 = ~t1;
         check1("rnor", ~|a, t2);
         check1("lnot", !a, t2);
         t1 = 1'b0;
         for (int i = 0; i < W; i++) t1 = t1 ^ a[i];
         check1("rxor", ^a, t1);
         t2 = ~t1;
         check1("rxnor", ~^a, t2);

         // Truth tests: true only if a bit is known to be one
         t2 = 1'b0;
         if (a) t2 = 1'b1;
         t1 = 1'b0;
         for (int i = 0; i < W; i++) if (a[i] === 1'b1) t1 = 1'b1;
         check1("test", t2, t1);
         t2 = 1'b0;
         if (!a) t2 = 1'b1;
         t1 = 1'b0;
         t1 = 1'b1;
         for (int i = 0; i < W; i++) t1 = t1 & (a[i] === 1'b0);
         check1("nottest", t2, t1);

         // Conditional expressions with known and unknown conditions
         case (it % 4)
            0: c = 1'b0;
            1: c = 1'b1;
            2: c = 1'bx;
            3: c = 1'bz;
         endcase
         for (int i = 0; i < W; i++)
            want[i] = c === 1'b1 ? a[i]
                    : c === 1'b0 ? b[i]
                    : (a[i] === b[i] ? a[i] : 1'bx);
         r = c ? a : b;
         check("cond", r, want);

         // Zero and sign extension from narrow and wide values
         narrow = next();
         if (it % 7 == 0)
            narrow[below(32)] = 1'bx;
         big = {narrow[3:0], a};
         zx = a;
         zxwant = '0;
         for (int i = 0; i < W; i++) zxwant[i] = a[i];
         check("zext", zx, zxwant);
         sa = a;
         sx = sa;
         sxwant = '0;
         for (int i = 0; i < W + 71; i++) sxwant[i] = i < W ? a[i] : a[W-1];
         check("sext", sx, sxwant);
         zx = narrow;
         zxwant = '0;
         for (int i = 0; i < 32; i++) zxwant[i] = narrow[i];
         check("zextn", zx, zxwant);
         sx = $signed(narrow);
         for (int i = 0; i < W + 71; i++) sxwant[i] = i < 32 ? narrow[i] : narrow[31];
         check("sextn", sx, sxwant);
         zx = big;
         zxwant = '0;
         for (int i = 0; i < W + 4; i++) zxwant[i] = big[i];
         check("zextw", zx, zxwant);
         // Truncation and a four-state value converted to two-state
         r = big[W-1:0];
         check("trunc", r, a);
         begin
            bit [W-1:0] two;
            two = a;
            for (int i = 0; i < W; i++) want[i] = (a[i] === 1'b1);
            check("to2", two, want);
         end
         // Unknown bits anywhere
         t1 = 1'b0;
         for (int i = 0; i < W; i++) if (a[i] !== 1'b0 && a[i] !== 1'b1) t1 = 1'b1;
         check1("isunknown", $isunknown(a), t1);
      end
      $display("W=%0d: %0d checks, %0d errors", W, checks, errors);
   end
endmodule

module vlog_wide_inline3;
   wchk #(.W(65))  u65();
   wchk #(.W(100)) u100();
   wchk #(.W(128)) u128();
   wchk #(.W(129)) u129();
   wchk #(.W(200)) u200();
   wchk #(.W(256)) u256();
   wchk #(.W(265)) u265();
   wchk #(.W(512), .N(40)) u512();
endmodule
