// Test static task formal argument storage per IEEE 1800-2017 13.3.2:
// output arguments retain values between calls and inout arguments are
// shared across concurrent activations.

module vlog_static_task_args1;
   task inc_out(output int x);
      x = #1 x + 1;
   endtask

   int expected;
   task share_inout(inout int x);
      #5;
      if (x !== expected) begin
         $display("FAILED: x=%0d exp=%0d", x, expected);
         $fatal;
      end
   endtask

   int r;
   initial begin
      r = 99;
      inc_out(r);
      if (r !== 1) $fatal;
      r = 42;
      inc_out(r);
      if (r !== 2) $fatal;
      inc_out(r);
      if (r !== 3) $fatal;

      expected = 7;
      fork
         begin
            static int a = 1;
            share_inout(a);
            if (a !== 7) $fatal;
         end
      join_none
      #2;
      fork
         begin
            static int b = 7;
            share_inout(b);
            if (b !== 7) $fatal;
         end
      join_none
      #10;

      $display("PASSED");
      $finish;
   end
endmodule
