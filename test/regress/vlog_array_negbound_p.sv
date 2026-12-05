// IEEE 1800-2017 21.2.1.7: the %p conversion shows every element of an
// unpacked array including those at negative indices and arrays of arrays
// with non-zero left bounds, ascending and descending.
module vlog_array_negbound_p;
  typedef logic [6:0] row_t[3:1];
  typedef row_t mneg_t[-1:0];
  typedef row_t mmix_t[1:-1];
  typedef row_t masc_t[2:3];
  typedef logic [6:0] vneg_t[-1:0];

  logic [6:0] a[-1:0][3:1];
  logic [6:0] b[1:-1][3:1];
  logic [6:0] c[2:3][3:1];
  logic [6:0] v[-2:1];
  int errors = 0;

  function automatic mneg_t gneg();
    mneg_t y = '{'{1, 2, 3}, '{4, 5, 6}};
    return y;
  endfunction

  function automatic mmix_t gmix();
    mmix_t y = '{'{1, 2, 3}, '{4, 5, 6}, '{7, 8, 9}};
    return y;
  endfunction

  task automatic tneg(output mneg_t y);
    y = '{'{1, 2, 3}, '{4, 5, 6}};
    if ($sformatf("%p", y) != "'{'{1, 2, 3}, '{4, 5, 6}}") begin
      $display("FAIL: in task %p", y);
      errors++;
    end
  endtask

  task check(string got, string exp);
    if (got != exp) begin
      $display("FAIL: got %s expected %s", got, exp);
      errors++;
    end
  endtask

  initial begin
    mneg_t loc;
    vneg_t vl;
    masc_t mc;
    a = gneg();
    check($sformatf("%p", a), "'{'{1, 2, 3}, '{4, 5, 6}}");
    tneg(a);
    check($sformatf("%p", a), "'{'{1, 2, 3}, '{4, 5, 6}}");
    b = gmix();
    check($sformatf("%p", b), "'{'{1, 2, 3}, '{4, 5, 6}, '{7, 8, 9}}");
    c = '{'{1, 2, 3}, '{4, 5, 6}};
    check($sformatf("%p", c), "'{'{1, 2, 3}, '{4, 5, 6}}");
    v = '{1, 2, 3, 4};
    check($sformatf("%p", v), "'{1, 2, 3, 4}");
    loc = gneg();
    check($sformatf("%p", loc), "'{'{1, 2, 3}, '{4, 5, 6}}");
    vl = '{8, 9};
    check($sformatf("%p", vl), "'{8, 9}");
    mc = '{'{1, 2, 3}, '{4, 5, 6}};
    check($sformatf("%p", mc), "'{'{1, 2, 3}, '{4, 5, 6}}");
    check($sformatf("%0p", v), "'{1,2,3,4}");
    if (errors == 0) $display("PASSED");
    else $display("FAILED %0d", errors);
  end
endmodule
