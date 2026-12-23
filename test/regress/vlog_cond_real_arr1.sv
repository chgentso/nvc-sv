// Conditional expression (?:) on unpacked arrays of real (1D and 2D,
// dynamic array conversion, pattern arm, function argument) and 2D
// non-vector unpacked arrays under known and unknown (x/z) conditions.
module vlog_cond_real_arr1;
  typedef struct { int x; } box_t;

  function automatic real sum2(real x[2]);
    return x[0] + x[1];
  endfunction

  function automatic real sum2d(real x[2][2]);
    return x[0][0] + x[0][1] + x[1][0] + x[1][1];
  endfunction

  real a[2] = '{1.5, 2.5};
  real b[2] = '{1.5, 3.5};
  real c[2];
  real d[];

  real a2[2][2] = '{'{1.5, 2.5}, '{3.5, 4.5}};
  real b2[2][2] = '{'{1.5, 9.5}, '{8.5, 4.5}};
  real c2[2][2];

  string sa2[2][2] = '{'{"aa", "bb"}, '{"cc", "dd"}};
  string sb2[2][2] = '{'{"aa", "xx"}, '{"yy", "dd"}};
  string sc2[2][2];

  box_t ba2[2][2] = '{'{'{1}, '{2}}, '{'{3}, '{4}}};
  box_t bb2[2][2] = '{'{'{1}, '{9}}, '{'{8}, '{4}}};
  box_t bc2[2][2];

  logic sel;

  initial begin
    sel = 1'b1;
    d = sel ? a : b;
    if (d.size() != 2 || d[0] != 1.5 || d[1] != 2.5)
      $fatal(1, "FAIL dyn 1");
    if (sum2(sel ? a : b) != 4.0)
      $fatal(1, "FAIL sum2 1");

    sel = 1'b0;
    d = sel ? a : b;
    if (d.size() != 2 || d[0] != 1.5 || d[1] != 3.5)
      $fatal(1, "FAIL dyn 0");
    if (sum2(sel ? a : b) != 5.0)
      $fatal(1, "FAIL sum2 0");

    sel = 1'bx;
    c = sel ? a : b;
    if (c[0] != 1.5 || c[1] != 0.0)
      $fatal(1, "FAIL fixed 1D real x");
    d = sel ? a : b;
    if (d.size() != 2 || d[0] != 1.5 || d[1] != 0.0)
      $fatal(1, "FAIL dyn 1D real x");
    d = sel ? a : '{1.5, 3.5};
    if (d.size() != 2 || d[0] != 1.5 || d[1] != 0.0)
      $fatal(1, "FAIL dyn pat real x");
    if (sum2(sel ? a : b) != 1.5)
      $fatal(1, "FAIL sum2 x");
    if (sum2d(sel ? a2 : b2) != 6.0)
      $fatal(1, "FAIL sum2d x");

    c2 = sel ? a2 : b2;
    if (c2[0][0] != 1.5 || c2[0][1] != 0.0 || c2[1][0] != 0.0 || c2[1][1] != 4.5)
      $fatal(1, "FAIL 2D real x");

    sc2 = sel ? sa2 : sb2;
    if (sc2[0][0] != "aa" || sc2[0][1] != "" || sc2[1][0] != "" || sc2[1][1] != "dd")
      $fatal(1, "FAIL 2D string x");

    bc2 = sel ? ba2 : bb2;
    if (bc2[0][0].x != 1 || bc2[0][1].x != 0 || bc2[1][0].x != 0 || bc2[1][1].x != 4)
      $fatal(1, "FAIL 2D struct x");

    $display("PASSED");
  end
endmodule
