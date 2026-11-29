// A net driven by a continuous assignment in an island keeps the forced
// value after a procedural release until its driver is evaluated again,
// as with --rtl-islands=off
module relread1_and(input a, input b, output y);
   assign y = a & b;
endmodule

module vlog_island_relread1;
   reg a = 0, b = 1;
   wire y;
   relread1_and u(a, b, y);
   always @(posedge y) $display("%0t posedge y", $time);
   always @(negedge y) $display("%0t negedge y", $time);
   initial begin
      #10 a = 1;
      #10 force u.y = 1'b0;
      #10 release u.y;
      $display("%0t after release y=%b", $time, y);
      #0 $display("%0t #0 y=%b", $time, y);
      #10 force u.y = 1'b1;
      #5 a = 0;
      #5 release u.y;
      $display("%0t after release y=%b", $time, y);
      #1 $display("%0t y=%b", $time, y);
      #10 $finish;
   end
endmodule
