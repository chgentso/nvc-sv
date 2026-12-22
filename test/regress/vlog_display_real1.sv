// Bare real and realtime arguments in display/format tasks should be
// formatted as floating-point numbers rather than padded rounded integers.
module vlog_display_real1;
  parameter IMP_R = -2.5;
  parameter real P_R = 3;
  parameter realtime P_RT = 4;
  localparam LIMP_R = 1.25;
  localparam real LP_R = -1;
  localparam realtime LP_RT = 2;

  real r, arr[];
  realtime rt;
  string s;
  int errs = 0;

  task automatic check(string got, string exp, string what);
    if (got != exp) begin
      $display("FAILED %s: got [%s] exp [%s]", what, got, exp);
      errs++;
    end
  endtask

  initial begin
    r = 1.0;
    rt = 2.0;
    arr = new[2];
    arr[0] = 3.5;
    arr[1] = -0.25;

    check($sformatf("r=", r,, "rt=", rt),
          "r=1.00000 rt=2.00000", "vars");
    check($sformatf("c=", 1.5,, "n=", -3.0),
          "c=1.50000 n=-3.00000", "constants");
    check($sformatf("p=", IMP_R,, P_R,, P_RT),
          "p=-2.50000 3.00000 4.00000", "params");
    check($sformatf("lp=", LIMP_R,, LP_R,, LP_RT),
          "lp=1.25000 -1.00000 2.00000", "localparams");
    check($sformatf("e=", r + 0.5,, arr[0],, arr[1]),
          "e=1.50000 3.50000 -0.250000", "expr_and_dyn");
    check($sformatf("pi=", 3.14159),
          "pi=3.14159", "six_sig");

    // Explicit %g keeps C-style formatting (no trailing zeros)
    check($sformatf("%g %g", r, 100000.0), "1 100000", "explicit_g");

    $display("vars=", r,, rt);
    if (errs == 0)
      $display("PASSED");
    else
      $fatal(1, "failed with %0d errors", errs);
  end
endmodule
