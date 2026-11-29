// Addition, subtraction, negation and comparison of vectors wider than 64
// bits, which the JIT expands inline up to 256 bits for arithmetic and 512
// bits for comparison; every result is also computed one bit at a time

module achk #(parameter W = 65, parameter N = 100);
   logic [W-1:0]        a, b, r, want;
   logic signed [W-1:0] sa, sb;
   int                  errors = 0, checks = 0;
   logic [63:0]         lfsr = 64'h2545_f491_4f6c_dd1d + W;
   logic                c, t1;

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

   task automatic fill(output logic [W-1:0] v, input int mode);
      for (int i = 0; i < W; i++)
         v[i] = below(2);
      if (mode == 1)
         v[below(W)] = 1'bx;
      else if (mode == 2)
         v[below(W)] = 1'bz;
      else if (mode == 3)
         v = '0;
      else if (mode == 4)
         v = '1;
      else if (mode == 5)
         v = {1'b1, {W-1{1'b0}}};
      else if (mode == 6)
         v = {1'b0, {W-1{1'b1}}};
   endtask

   task automatic check(string what, logic [511:0] got, logic [511:0] exp);
      checks++;
      if (got !== exp) begin
         errors++;
         $display("W=%0d MISMATCH %s: %h vs %h", W, what, got, exp);
      end
   endtask

   function automatic logic known(logic [W-1:0] v);
      return v === v;
   endfunction

   // Bit-serial sum or difference of two known values
   function automatic logic [W-1:0] serial(logic [W-1:0] x, logic [W-1:0] y,
                                           bit sub);
      logic [W-1:0] res;
      logic carry;
      carry = sub;
      for (int i = 0; i < W; i++) begin
         logic yy;
         yy = sub ? ~y[i] : y[i];
         res[i] = x[i] ^ yy ^ carry;
         carry = (x[i] & yy) | (x[i] & carry) | (yy & carry);
      end
      return res;
   endfunction

   function automatic logic isx(logic [W-1:0] v);
      for (int i = 0; i < W; i++)
         if (v[i] !== 1'b0 && v[i] !== 1'b1)
            return 1'b1;
      return 1'b0;
   endfunction

   // Unsigned less than of two known values
   function automatic logic ult(logic [W-1:0] x, logic [W-1:0] y);
      for (int i = W - 1; i >= 0; i--) begin
         if (x[i] !== y[i])
            return y[i];
      end
      return 1'b0;
   endfunction

   initial begin
      for (int it = 0; it < N; it++) begin
         fill(a, it % 7);
         fill(b, (it / 7) % 7);
         sa = a;
         sb = b;

         want = (isx(a) || isx(b)) ? {W{1'bx}} : serial(a, b, 1'b0);
         r = a + b;
         check("add", r, want);
         want = (isx(a) || isx(b)) ? {W{1'bx}} : serial(a, b, 1'b1);
         r = a - b;
         check("sub", r, want);
         want = isx(a) ? {W{1'bx}} : serial('0, a, 1'b1);
         r = -a;
         check("neg", r, want);

         // Comparisons
         c = (isx(a) || isx(b)) ? 1'bx : ult(a, b);
         check("lt", a < b, c);
         c = (isx(a) || isx(b)) ? 1'bx : ult(b, a);
         check("gt", a > b, c);
         c = (isx(a) || isx(b)) ? 1'bx : !ult(b, a);
         check("le", a <= b, c);
         c = (isx(a) || isx(b)) ? 1'bx : !ult(a, b);
         check("ge", a >= b, c);
         c = (isx(a) || isx(b)) ? 1'bx
           : ((a[W-1] != b[W-1]) ? a[W-1] : ult(a, b));
         check("slt", sa < sb, c);
         c = (isx(a) || isx(b)) ? 1'bx
           : ((a[W-1] != b[W-1]) ? b[W-1] : ult(b, a));
         check("sgt", sa > sb, c);
         c = (isx(a) || isx(b)) ? 1'bx
           : ((a[W-1] != b[W-1]) ? a[W-1] : !ult(b, a));
         check("sle", sa <= sb, c);
         c = (isx(a) || isx(b)) ? 1'bx
           : ((a[W-1] != b[W-1]) ? b[W-1] : !ult(a, b));
         check("sge", sa >= sb, c);

         // Equality and wildcard comparison
         t1 = 1'b1;
         for (int i = 0; i < W; i++) t1 = t1 & (a[i] == b[i]);
         check("eq", a == b, t1);
         c = ~t1;
         check("ne", a != b, c);
         t1 = 1'b1;
         for (int i = 0; i < W; i++)
            if (a[i] !== 1'bx && a[i] !== 1'bz && b[i] !== 1'bx
                && b[i] !== 1'bz && a[i] !== b[i])
               t1 = 1'b0;
         check("wild", a ==? b, t1);
         t1 = 1'b1;
         for (int i = 0; i < W; i++)
            if (a[i] !== b[i]) t1 = 1'b0;
         check("ceq", a === b, t1);

         // Equal values (the second operand is a copy)
         b = a;
         check("eq2", a == b, isx(a) ? 1'bx : 1'b1);
         check("ceq2", a === b, 1'b1);
         check("lt2", a < b, isx(a) ? 1'bx : 1'b0);
         check("le2", a <= b, isx(a) ? 1'bx : 1'b1);
      end

      // case, casez and casex on wide selectors
      begin
         logic [W-1:0] sel;
         int hits;
         hits = 0;
         for (int it = 0; it < N; it++) begin
            fill(sel, it % 7);
            casez (sel)
               {W{1'b0}}: hits += 1;
               {1'b1, {W-1{1'b?}}}: hits += 2;
               {{W-1{1'b?}}, 1'b1}: hits += 4;
               {1'bx, {W-1{1'bz}}}: hits += 8;
               default: hits += 16;
            endcase
            casex (sel)
               {W{1'b1}}: hits += 32;
               {1'bx, {W-1{1'b?}}}: hits += 64;
               {1'b0, {W-2{1'b?}}, 1'b0}: hits += 128;
               default: hits += 256;
            endcase
         end
         $display("W=%0d: case hits %0d", W, hits);
      end

      $display("W=%0d: %0d checks, %0d errors", W, checks, errors);
   end
endmodule

module vlog_wide_inline4;
   achk #(.W(65))  u65();
   achk #(.W(100)) u100();
   achk #(.W(128)) u128();
   achk #(.W(129)) u129();
   achk #(.W(200)) u200();
   achk #(.W(256)) u256();
   achk #(.W(265)) u265();
   achk #(.W(512), .N(40)) u512();
endmodule
