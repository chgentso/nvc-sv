// Test parsing intra-assignment delay immediately adjacent to a based literal.

module vlog_parse_delay1;
   logic [7:0] x;

   initial begin
      x = 8'hff;
      x = #1'b0;
      if (x !== 8'h00 || $time != 1) begin
         $display("FAILED: x=%h t=%0t", x, $time);
         $fatal;
      end
      x = #2'h5a;
      if (x !== 8'h5a || $time != 3) begin
         $display("FAILED: x=%h t=%0t", x, $time);
         $fatal;
      end
      $display("PASSED");
      $finish;
   end
endmodule
