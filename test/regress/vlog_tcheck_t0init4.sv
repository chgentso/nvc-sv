`timescale 1ns/100ps
// A timing check ignores the first change of a signal at time zero unless
// --strict-timing-checks is given (vlog_tcheck_t0init4.sh).  The signals
// come from a module with synthesisable logic only, which the RTL islands,
// svsim and the core engine run.
module tcell (input r, d);
  reg n;
  integer c = 0;
  specify
    $hold(posedge r, negedge d, 5, n);
  endspecify
  always @(n) if ($time > 0) c++;
endmodule

module drv (output wire w, output logic v, output bit b);
  assign w = 1'b1;           // z to 1 at time zero
  always_comb v = 1'b1;      // x to 1
  always_comb b = 1'b1;      // 0 to 1 of a two-state variable
endmodule

module vlog_tcheck_t0init4;
  reg d = 1;
  wire w;
  logic v;
  bit b;
  drv g (.*);
  tcell cw (.r(w), .d(d));
  tcell cv (.r(v), .d(d));
  tcell cb (.r(b), .d(d));

  initial begin
    #1 d = 0;                // Within the hold limit of time zero
    #10;
    $display("net=%0d var=%0d bit=%0d", cw.c, cv.c, cb.c);
    $finish;
  end
endmodule
