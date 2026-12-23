module vlog_unpacked_concat_splice1;
   typedef int pair_t[2];

   function automatic pair_t make_pair(int a, int b);
      return '{a, b};
   endfunction

   localparam int LP[4] = {make_pair(10, 20), 30, 40};
   localparam int LP_FIRST = LP[0];

   initial begin
      localparam int BLP[4] = {make_pair(1, 2), 7, 8};
      automatic int r[4] = {make_pair(3, 4), 5, 6};
      int x[3];
      int y[3];

      if (LP_FIRST !== 10 || LP[1] !== 20 || LP[2] !== 30 || LP[3] !== 40) begin
         $display("FAILED LP: %0d %0d %0d %0d", LP[0], LP[1], LP[2], LP[3]);
         $fatal(1);
      end

      if (BLP[0] !== 1 || BLP[1] !== 2 || BLP[2] !== 7 || BLP[3] !== 8) begin
         $display("FAILED BLP: %0d %0d %0d %0d", BLP[0], BLP[1], BLP[2], BLP[3]);
         $fatal(1);
      end

      if (r[0] !== 3 || r[1] !== 4 || r[2] !== 5 || r[3] !== 6) begin
         $display("FAILED r: %0d %0d %0d %0d", r[0], r[1], r[2], r[3]);
         $fatal(1);
      end

      x = {pair_t'{11, 22}, 33};
      if (x[0] !== 11 || x[1] !== 22 || x[2] !== 33) begin
         $display("FAILED x: %0d %0d %0d", x[0], x[1], x[2]);
         $fatal(1);
      end

      y = {make_pair(44, 55), 66};
      if (y[0] !== 44 || y[1] !== 55 || y[2] !== 66) begin
         $display("FAILED y: %0d %0d %0d", y[0], y[1], y[2]);
         $fatal(1);
      end

      $display("PASSED");
      $finish;
   end
endmodule
