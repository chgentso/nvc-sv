// Test that disable cancels a task suspended in an intra-assignment delay
// or event control without performing the assignment (IEEE 1800-2017 9.6.2).

module vlog_disable_intra1;
   int val = 0;
   event ev;

   task do_delay;
      val = #4 1;
   endtask

   task do_event;
      val = @(ev) 2;
   endtask

   initial begin
      fork
         do_delay();
         begin
            #2;
            disable do_delay;
         end
      join
      #5;
      if (val !== 0) begin
         $display("FAILED delay: val=%0d exp=0", val);
         $fatal;
      end

      fork
         do_event();
         begin
            #1;
            disable do_event;
            #1;
            ->ev;
         end
      join
      #2;
      if (val !== 0) begin
         $display("FAILED event: val=%0d exp=0", val);
         $fatal;
      end

      $display("PASSED");
      $finish;
   end
endmodule
