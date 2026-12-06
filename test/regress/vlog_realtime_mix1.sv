// realtime, real, shortreal and integer operands in one expression.
module vlog_realtime_mix1;
  realtime t_in;
  real div;
  shortreal sr;
  integer n;
  realtime t_vco, e;
  initial begin
    t_in = 2.5; div = 2.0; n = 3; sr = 0.5;
    t_vco = ((t_in * n) / div);
    e = ((t_in - ((t_vco * 2 * div) / n)) / 2) + sr;
    if (t_vco != 3.75) $display("FAILED: t_vco=%f", t_vco);
    else if (e != -0.75) $display("FAILED: e=%f", e);
    else $display("PASSED");
  end
endmodule
