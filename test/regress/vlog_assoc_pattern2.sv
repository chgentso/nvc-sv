// IEEE 1800-2017 10.10 and 7.8: an item of an assignment pattern of an
// associative array whose elements are arrays or structures is itself an
// assignment pattern of the element type.
module vlog_assoc_pattern2;
  typedef struct { int x; byte y; } s_t;
  int si[string][int];
  int ib[int][bit [5:0]];
  int aq[string][$];
  s_t as[int];
  int errors = 0;
  initial begin
    si = '{"key1": '{2000: 5, 7: 8}, "key2": '{3000: 6}};
    ib = '{40000: '{6'd30: 1}, 50000: '{6'd40: 2}};
    aq = '{"a": '{1, 2, 3}, "b": '{}};
    as = '{3: '{x: 4, y: 5}, 9: '{6, 7}};
    if (si.size() != 2 || si["key1"].size() != 2 || si["key1"][2000] != 5
        || si["key1"][7] != 8 || si["key2"][3000] != 6) errors++;
    if (ib[40000][30] != 1 || ib[50000][40] != 2) errors++;
    if (aq["a"].size() != 3 || aq["a"][2] != 3 || aq["b"].size() != 0) errors++;
    if (as[3].x != 4 || as[3].y != 5 || as[9].x != 6 || as[9].y != 7) errors++;
    if (errors == 0) $display("PASSED");
    else $display("FAILED %p %p %p %p", si, ib, aq, as);
  end
endmodule
