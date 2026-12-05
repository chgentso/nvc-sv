// IEEE 1800-2017 33.4.1.6: the hierarchical name in an instance clause
// goes through the generate blocks enclosing the instance
module svconfig2_leaf (output int id);
  assign id = 1;
endmodule

module svconfig2_alt (output int id);
  assign id = 2;
endmodule

module svconfig2_mid (output int a, output int b, output int c,
                      output int d);
  if (1) begin : g
    svconfig2_leaf u (a);
    if (1) begin : h
      svconfig2_leaf v (b);
    end
  end
  for (genvar i = 0; i < 1; i++) begin : f
    svconfig2_leaf w (c);
  end
  svconfig2_leaf u (d);
endmodule

module svconfig2_top;
  int a1, b1, c1, d1, a2, b2, c2, d2;

  svconfig2_mid m1 (a1, b1, c1, d1);   // Unchanged
  svconfig2_mid m2 (a2, b2, c2, d2);   // g.u and g.h.v: alt

  initial begin
    #1;
    if (a1 != 1 || b1 != 1 || c1 != 1 || d1 != 1)
      $fatal(1, "m1: %0d %0d %0d %0d", a1, b1, c1, d1);
    if (a2 != 2 || b2 != 2 || c2 != 1 || d2 != 1)
      $fatal(1, "m2: %0d %0d %0d %0d", a2, b2, c2, d2);
    $display("PASSED");
  end
endmodule

config svconfig2;
  design work.svconfig2_top;
  default liblist work;
  instance svconfig2_top.m2.g.u use svconfig2_alt;
  instance svconfig2_top.m2.g.h.v use svconfig2_alt;
  instance svconfig2_top.m1.u.x use svconfig2_alt;   // Matches nothing
endconfig : svconfig2
