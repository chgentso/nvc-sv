// Copyright (C) 2026  Christos Gentsos
// Test assignment patterns as lvalues (unpacked arrays, packed/unpacked structs,
// nested patterns, NBA, and constant functions).

module vlog_lvalue_pattern1;
   typedef byte arr3_t[3];
   typedef struct packed { int hi; logic lo; } pstruct_t;
   typedef struct { real r; string s; } ustruct_t;

   function automatic arr3_t rotate_add(input arr3_t src);
      byte a, b, c;
      '{a, b, c} = src;
      arr3_t'{c, a, b} = '{a + 8'd1, b + 8'd1, c + 8'd1};
      return '{a, b, c};
   endfunction

   function automatic pstruct_t copy_ps(input pstruct_t src);
      int x;
      logic y;
      '{x, y} = src;
      return '{x + 1, ~y};
   endfunction

   localparam arr3_t C_ARR = rotate_add('{8'd10, 8'd20, 8'd30});
   localparam pstruct_t C_PS = copy_ps('{32'd41, 1'b0});

   logic [3:0] nx, ny;

   initial begin
      // Check constant function results
      if (C_ARR[0] !== 8'd21 || C_ARR[1] !== 8'd31 || C_ARR[2] !== 8'd11)
         $fatal(1, "C_ARR mismatch: %0d %0d %0d", C_ARR[0], C_ARR[1], C_ARR[2]);
      if (C_PS.hi !== 42 || C_PS.lo !== 1'b1)
         $fatal(1, "C_PS mismatch: %0d %b", C_PS.hi, C_PS.lo);

      // Nested lvalue pattern unpacking fixed array of packed vectors
      begin
         logic [4:0] data[2];
         logic [4:0] head;
         logic b4, b3, b2, b1, b0;
         data[0] = 5'b10101;
         data[1] = 5'b11010;
         '{head, '{b4, b3, b2, b1, b0}} = data;
         if (head !== 5'b10101 || {b4, b3, b2, b1, b0} !== 5'b11010)
            $fatal(1, "nested mismatch: %b %b", head, {b4, b3, b2, b1, b0});
      end

      // Named struct keys
      begin
         automatic pstruct_t ps = '{32'h1234, 1'b1};
         int got_hi;
         logic got_lo;
         '{lo: got_lo, hi: got_hi} = ps;
         if (got_hi !== 32'h1234 || got_lo !== 1'b1)
            $fatal(1, "named struct mismatch: %h %b", got_hi, got_lo);
      end

      // Unpacked struct
      begin
         automatic ustruct_t us = '{2.5, "ok"};
         real gr;
         string gs;
         '{gr, gs} = us;
         if (gr != 2.5 || gs != "ok")
            $fatal(1, "unpacked struct mismatch: %f %s", gr, gs);
      end

      // Nonblocking assignment with lvalue pattern
      begin
         logic [3:0] pair[2];
         pair[0] = 4'hA;
         pair[1] = 4'h5;
         nx = 4'h0;
         ny = 4'h0;
         '{nx, ny} <= pair;
         #1;
         if (nx !== 4'hA || ny !== 4'h5)
            $fatal(1, "NBA mismatch: %h %h", nx, ny);
      end

      $display("PASSED");
   end
endmodule
