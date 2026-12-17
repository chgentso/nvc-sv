// A parameter of a dynamic array or queue type whose value is an unpacked
// array concatenation (IEEE 1800-2017 10.10) holds those elements, in a
// package, a module and a function, and as a set of an inside expression

package vlog_dynparam1_pkg;
   parameter bit [11:0] OFFS[] = {12'h000, 12'h004, 12'h014, 12'h018};

   class checker_c;
      function bit known(bit [23:0] addr);
         bit r;
         r = addr[11:0] inside {OFFS};
         return r;
      endfunction
   endclass
endpackage

module vlog_dynparam1;
   import vlog_dynparam1_pkg::*;

   localparam int Q[$] = {3, 5, 7};
   localparam byte E[] = {8'd1, 8'd2};

   function automatic int sum();
      parameter int L[] = {10, 20, 30};
      int s = 0;
      foreach (L[i])
         s += L[i];
      return s;
   endfunction

   int errors = 0;

   task automatic check(input bit ok, input string what);
      if (!ok) begin
         $display("FAILED %s", what);
         errors++;
      end
   endtask

   initial begin
      static checker_c c = new;
      check($size(OFFS) == 4, "size of OFFS");
      check(OFFS[2] == 12'h014, "OFFS[2]");
      check(c.known(24'h000014), "inside 14");
      check(!c.known(24'h000010), "not inside 10");
      check(Q.size() == 3 && Q[1] == 5, "queue");
      check(E.size() == 2 && E[0] == 1 && E[1] == 2, "dynamic array");
      check(sum() == 60, "parameter in a function");
      if (errors == 0)
         $display("PASSED");
   end
endmodule
