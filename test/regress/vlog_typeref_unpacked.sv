// IEEE 1800-2017 6.23: the type operator applied to a variable gives its
// type including its unpacked dimensions (7.4).
module vlog_typeref_unpacked;
  bit [7:0] ar[3] = '{1, 2, 3};
  int m[2][4];
  type(ar) ar2;
  type(m) m2;
  int errors = 0;

  initial begin
    ar2 = ar;
    ar2[1] = 9;
    m2[1][3] = 5;
    if ($bits(type(ar)) != 24 || $bits(type(m)) != 256) errors++;
    if ($size(ar2) != 3 || $size(m2) != 2 || $size(m2[0]) != 4) errors++;
    if (ar2 != '{1, 9, 3} || ar != '{1, 2, 3}) errors++;
    if (m2[1][3] != 5 || m[1][3] != 0) errors++;
    if (errors == 0) $display("PASSED");
    else $display("FAILED %0d", errors);
  end
endmodule
