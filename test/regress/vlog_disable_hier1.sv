// Test hierarchical disable of a named fork in another module instance
// terminates only that instance's fork (IEEE 1800-2017 9.6.2, A.6.5).

module worker (
   output bit hit,
   output bit done
);
   initial begin : run
      fork : bg
         begin
            #5;
            hit = 1'b1;
         end
      join_none
      #6;
      done = 1'b1;
   end
endmodule

module stopper (
   output bit own_hit
);
   initial begin
      fork : local_bg
         begin
            #2;
            disable vlog_disable_hier1.u2.run.bg;
         end
         begin
            #4;
            own_hit = 1'b1;
         end
      join
   end
endmodule

module vlog_disable_hier1;
   bit h0, d0, h1, d1, h2, d2, own_hit;

   worker  u0 (.hit(h0), .done(d0));
   worker  u1 (.hit(h1), .done(d1));
   worker  u2 (.hit(h2), .done(d2));
   stopper st (.own_hit(own_hit));

   initial begin
      #1;
      disable u0.run.bg;
      #7;
      if (d0 !== 1'b1 || h0 !== 1'b0) $fatal;
      if (d1 !== 1'b1 || h1 !== 1'b1) $fatal;
      if (d2 !== 1'b1 || h2 !== 1'b0) $fatal;
      if (own_hit !== 1'b1) $fatal;
      $display("PASSED");
      $finish;
   end
endmodule
