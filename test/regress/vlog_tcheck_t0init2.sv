`timescale 1ns/100ps
// A two-state variable starts at zero: its first change at time zero is
// not an event for a timing check, as the change out of x or z of a
// four-state one (vlog_tcheck_t0init1).  The checks marked "Process" have
// a condition the table-driven stage does not take, so a process lowered
// for the check decides the events.

// The reference has only posedge events: the port shares the actual
module cpos (input r, d, en);
  reg n1, n2;
  integer c1 = 0, c2 = 0;
  specify
    $hold(posedge r, negedge d, 5, n1);
    $hold(posedge r &&& (en ^ 1'b0), negedge d, 5, n2);  // Process
  endspecify
  always @(n1) if ($time > 0) c1++;
  always @(n2) if ($time > 0) c2++;
endmodule

// The data has level events: the port has a net of its own
module clvl (input s, c, en);
  reg n1, n2;
  integer c1 = 0, c2 = 0;
  specify
    $setup(s, posedge c, 5, n1);
    $setup(s &&& (en ^ 1'b0), posedge c, 5, n2);  // Process
  endspecify
  always @(n1) if ($time > 0) c1++;
  always @(n2) if ($time > 0) c2++;
endmodule

// A falling reference
module cneg (input r, d, en);
  reg n1, n2;
  integer c1 = 0, c2 = 0;
  specify
    $hold(negedge r, negedge d, 5, n1);
    $hold(negedge r &&& (en ^ 1'b0), negedge d, 5, n2);  // Process
  endspecify
  always @(n1) if ($time > 0) c1++;
  always @(n2) if ($time > 0) c2++;
endmodule

// Delayed signals: with a zero delay the stage watches the original
module csh (input clk, d, en);
  wire dclk, dd;
  reg n1, n2;
  integer c1 = 0, c2 = 0;
  specify
    $setuphold(posedge clk, negedge d, 1, 5, n1,,, dclk, dd);
    $setuphold(posedge clk &&& (en ^ 1'b0), negedge d, 1, 5, n2,,,
               dclk, dd);  // Process
  endspecify
  always @(n1) if ($time > 0) c1++;
  always @(n2) if ($time > 0) c2++;
endmodule

// A packed two-state variable a process assigns at time zero
module cpk (input a, d, c, en);
  bit [1:0] q;
  reg n1, n2, n3, n4;
  integer c1 = 0, c2 = 0, c3 = 0, c4 = 0;
  always @* q = {a, a};
  specify
    $hold(posedge q[1], negedge d, 5, n1);
    $hold(posedge q[1] &&& (en ^ 1'b0), negedge d, 5, n2);
    $setup(q, posedge c, 5, n3);
    $setup(q &&& (en ^ 1'b0), posedge c, 5, n4);
  endspecify
  always @(n1) if ($time > 0) c1++;
  always @(n2) if ($time > 0) c2++;
  always @(n3) if ($time > 0) c3++;
  always @(n4) if ($time > 0) c4++;
endmodule

module vlog_tcheck_t0init2;
  reg d = 1, c = 0, a = 1;
  bit b1, b2, bs;
  reg r1, r2;   // Two-state with --2state=all

  // Changes at time zero that are edges: from a known value of a
  // four-state variable, and away from 1 of a two-state one
  reg k = 0;
  bit bn = 1;

  // A variable no process writes is still x unless --2state=all
  reg probe;

  cpos pb (.r(b1), .d(d), .en(1'b1));
  clvl lb (.s(b2), .c(c), .en(1'b1));
  cpos pr (.r(r1), .d(d), .en(1'b1));
  clvl lr (.s(r2), .c(c), .en(1'b1));
  cpk  pk (.a(a), .d(d), .c(c), .en(1'b1));
  cpos pkn (.r(k), .d(d), .en(1'b1));
  cneg nb (.r(bn), .d(d), .en(1'b1));
  csh  sb (.clk(bs), .d(d), .en(1'b1));

  integer kexp;

  initial begin
    {b1, b2, r1, r2, k, bn, bs} = 7'b1111101;
    #2 d = 0;                   // Within the limits of time zero
    #1 c = 1;
    kexp = (probe === 1'bx) ? 2 : 1;   // Hidden in two-state (TODO.md)
    #7 {b1, b2, r1, r2, a, k, bn, bs} = 8'b00000010;  // 10
    d = 1;
    c = 0;
    #10 {b1, b2, r1, r2, a, k, bn, bs} = 8'b11111101;  // 20: real edges
    #2 d = 0;                   // 22: every $hold
    #1 c = 1;                   // 23: every $setup
    #10;
    if ({pb.c1, pb.c2, lb.c1, lb.c2} === {4{32'd1}}
        && {pr.c1, pr.c2, lr.c1, lr.c2} === {4{32'd1}}
        && {pk.c1, pk.c2, pk.c3, pk.c4} === {4{32'd1}}
        && pkn.c1 == kexp && pkn.c2 == kexp
        && nb.c1 == 2 && nb.c2 == 2
        && sb.c1 == 1 && sb.c2 == 1)
      $display("PASSED");
    else
      $display({"FAILED %0d%0d%0d%0d %0d%0d%0d%0d %0d%0d%0d%0d",
                " %0d%0d/%0d %0d%0d %0d%0d"},
               pb.c1, pb.c2, lb.c1, lb.c2, pr.c1, pr.c2, lr.c1, lr.c2,
               pk.c1, pk.c2, pk.c3, pk.c4, pkn.c1, pkn.c2, kexp,
               nb.c1, nb.c2, sb.c1, sb.c2);
    $finish;
  end
endmodule
