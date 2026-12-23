// Test cascaded continuous assign + net delay (separate inertial stages)
// and that a net declaration assignment delay does not apply to other drivers
// of the same net (IEEE 1800-2017 10.3.3).

module vlog_net_delay1;
   bit [3:0] cyc = 0;
   wire [3:0] x;
   wire [3:0] #3 val1;
   wire [3:0] #3 val2;
   wire [3:0] #3 val5 = x;

   assign val1 = cyc;
   assign #3 val2 = cyc;
   assign val5 = cyc;

   initial begin
      // Step cyc every 4 time units (> #3, < #6)
      #2;
      for (int i = 1; i <= 6; i++) begin
         cyc = i;
         #1;
         if (val5 !== cyc) begin
            $display("FAILED: val5=%h exp=%h at t=%0t", val5, cyc, $time);
            $fatal;
         end
         if (i >= 3) begin
            if (val1 !== i - 1) begin
               $display("FAILED: val1=%h exp=%h at t=%0t", val1, i - 1, $time);
               $fatal;
            end
            if (val2 !== i - 2) begin
               $display("FAILED: val2=%h exp=%h at t=%0t", val2, i - 2, $time);
               $fatal;
            end
         end
         #3;
      end
      $display("PASSED");
      $finish;
   end
endmodule
