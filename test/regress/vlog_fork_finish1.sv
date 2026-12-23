// Test that a fork...join_none child does not run after the parent calls $finish.

module vlog_fork_finish1;
   initial begin
      fork
         begin
            $display("FAILED: join_none child ran after $finish");
            $fatal;
         end
      join_none
      $display("PASSED");
      $finish;
   end
endmodule
