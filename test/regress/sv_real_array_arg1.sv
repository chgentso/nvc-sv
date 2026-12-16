// Unpacked arrays of real as subroutine arguments (IEEE 1800-2017 13.5)
module sv_real_array_arg1;
  real a[0:3] = '{1.0, 2.0, 3.0, 4.0};
  real o[0:3];
  real m[0:1][0:1] = '{'{1.5, 2.5}, '{3.5, 4.5}};

  function automatic real tot(input real x [0:3]);
    real s = 0;
    foreach (x[i]) s += x[i];
    return s;
  endfunction

  function automatic real tot2(input real x [0:1][0:1]);
    return x[0][0] + x[0][1] + x[1][0] + x[1][1];
  endfunction

  task automatic dbl(input real x [0:3], output real y [0:3]);
    foreach (x[i]) y[i] = 2.0 * x[i];
  endtask

  task automatic inc(inout real x [0:3]);
    foreach (x[i]) x[i] += 1.0;
  endtask

  initial begin
    static real loc[0:3] = '{0.25, 0.25, 0.25, 0.25};
    dbl(a, o);
    if (tot(a) != 10.0 || tot(o) != 20.0 || tot('{0.5, 0.5, 0.5, 0.5}) != 2.0
        || tot(loc) != 1.0)
      $fatal(1, "FAILED: input %f %f", tot(a), tot(o));
    inc(a);
    if (a[0] != 2.0 || a[3] != 5.0) $fatal(1, "FAILED: inout");
    if (tot2(m) != 12.0) $fatal(1, "FAILED: 2-D");
    $display("PASSED");
  end
endmodule
