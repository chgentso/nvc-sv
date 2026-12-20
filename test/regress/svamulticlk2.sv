// Multi-clock failure detection, simultaneous ##0 vs ##1 semantics, and disable iff.
module svamulticlk2;
  logic c1 = 0, c2 = 0;
  logic a = 0, b = 0, rst = 0;
  int fail_non = 0, pass_0 = 0, fail_1 = 0, fail_dis = 0;

  // Simultaneous rising edges at t=5, 15, 25, ...
  always #5 begin
    c1 = ~c1;
    c2 = ~c2;
  end

  // At t=5: a=1, b=1 -> ##0 matches at t=5 (pass_0++).
  // At t=15: a=0, b=0 -> ##1 from t=5 checks b at t=15 -> fails (fail_1++).
  assert property (@(posedge c1) a |-> @(posedge c2) b)
    else fail_non++;

  assert property (@(posedge c1) a |-> (@(posedge c1) a ##0 @(posedge c2) b))
    pass_0++;

  assert property (@(posedge c1) a |=> @(posedge c2) b)
    else fail_1++;

  // disable iff aborts pending attempt when rst goes high between c1 and c2
  assert property (@(posedge c1) disable iff (rst) a |=> @(posedge c2) b)
    else fail_dis++;

  initial begin
    // t=0: a=1, b=1, rst=0
    a = 1; b = 1; rst = 0;
    // t=5: posedge c1 & c2 (a=1, b=1)
    #10;
    // t=10: drop a and b, pulse rst=1 to abort the disable-iff property
    a = 0; b = 0; rst = 1;
    #2;
    rst = 0;
    // t=15: posedge c1 & c2 (a=0, b=0) -> fail_1 fires, fail_dis was aborted
    #10;
    if (fail_non == 0 && pass_0 >= 1 && fail_1 == 1 && fail_dis == 0)
      $display("PASSED");
    else
      $display("FAILED non=%0d p0=%0d f1=%0d fdis=%0d",
               fail_non, pass_0, fail_1, fail_dis);
    $finish;
  end
endmodule
