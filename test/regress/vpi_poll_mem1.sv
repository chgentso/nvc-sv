module vpi_poll_mem1;
   // Operands compared by value are polled in each delta cycle where the
   // kernel cannot watch them.  Waiting must not use more memory as time
   // passes (vpi/vpi_poll_mem1.c).
   string s;
   int    q[$];
   int    ns, nq;

   always @(s) ns++;
   always @(q) nq++;
   always @(q or s) ;

   initial begin
      #10;
      s = "hello";
      q.push_back(1);
      #10;
      s = "hello";     // Same value: no event
      q[0] = 1;
   end
endmodule
