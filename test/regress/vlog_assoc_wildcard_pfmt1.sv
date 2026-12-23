module vlog_assoc_wildcard_pfmt1;
   initial begin
      int q[*];
      int qe[*];
      string s;

      s = $sformatf("%p", qe);
      if (s != "'{}") begin
         $display("FAILED empty: got='%s'", s);
         $fatal(1);
      end

      q = '{10: 1, 20: 2};
      s = $sformatf("%p", q);
      if (s != "'{10:1, 20:2}") begin
         $display("FAILED non-empty: got='%s'", s);
         $fatal(1);
      end

      $display("PASSED");
      $finish;
   end
endmodule
