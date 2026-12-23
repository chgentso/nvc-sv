// Test rise, fall, and turn-off delays on vector continuous assignments
// (IEEE 1800-2017 10.3.3).

module vlog_vec_delay1;
   logic [3:0] d = 4'h0;
   wire [3:0]  q2;
   wire [3:0]  q3;

   assign #(5, 3)    q2 = d;
   assign #(5, 3, 2) q3 = d;

   initial begin
      #6;
      if (q2 !== 4'h0 || q3 !== 4'h0) $fatal;

      // Zero to nonzero uses rise delay (5)
      d = 4'h3;
      #4;
      if (q2 !== 4'h0 || q3 !== 4'h0) $fatal;
      #1;
      if (q2 !== 4'h3 || q3 !== 4'h3) $fatal;

      // Nonzero to nonzero uses rise delay (5)
      d = 4'h5;
      #4;
      if (q2 !== 4'h3 || q3 !== 4'h3) $fatal;
      #1;
      if (q2 !== 4'h5 || q3 !== 4'h5) $fatal;

      // Nonzero to zero uses fall delay (3)
      d = 4'h0;
      #2;
      if (q2 !== 4'h5 || q3 !== 4'h5) $fatal;
      #1;
      if (q2 !== 4'h0 || q3 !== 4'h0) $fatal;

      // Transition to all-z uses turn-off delay (min(5,3)=3 for q2, 2 for q3)
      d = 4'h7;
      #5;
      if (q2 !== 4'h7 || q3 !== 4'h7) $fatal;
      d = 4'bzzzz;
      #1;
      if (q2 !== 4'h7 || q3 !== 4'h7) $fatal;
      #1;
      if (q2 !== 4'h7 || q3 !== 4'bzzzz) $fatal;
      #1;
      if (q2 !== 4'bzzzz) $fatal;

      // Pulse shorter than rise delay is rejected
      d = 4'h0;
      #3;
      d = 4'h9;
      #2;
      d = 4'h0;
      #4;
      if (q2 !== 4'h0 || q3 !== 4'h0) $fatal;

      $display("PASSED");
      $finish;
   end
endmodule
