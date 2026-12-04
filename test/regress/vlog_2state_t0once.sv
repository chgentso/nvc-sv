// --2state-time0: an always @(...) block runs once at time zero, also
// when an input has an event then, as a continuous assignment of a known
// value gives a net or a variable: that event is the change from x the
// run at time zero stands for (vlog_2state_t0once.sh).  A later change
// runs the block again
module vlog_2state_t0once;
  logic a = 1, b = 0;
  wire  n1, n0;
  logic v1;
  integer c1 = 0, c0 = 0, cv = 0, c2 = 0, ce = 0;

  assign n1 = a;
  assign n0 = b;
  assign v1 = a;

  always @(n1) c1 = c1 + 1;
  always @(n0) c0 = c0 + 1;
  always @(v1) cv = cv + 1;
  always @(n1 or v1) c2 = c2 + 1;
  // Event expressions which are not a plain name
  always @({n1, n0} or n1 & v1 or vlog_2state_t0once.n0 or {n0, v1}[1]) ce = ce + 1;

  initial begin
    #1 $display("t1: %0d %0d %0d %0d %0d", c1, c0, cv, c2, ce);
    a = 0;
    #1 $display("t2: %0d %0d %0d %0d %0d", c1, c0, cv, c2, ce);
    $finish;
  end
endmodule
