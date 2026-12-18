// IEEE 1800-2017 Table 28-5: an enabled bufif0, bufif1, notif0 or notif1
// with z (or x) data drives x, also when the data starts at z or changes
// to z, and with a delay
`timescale 1ns/1ns
module vlog_bufif1;
  logic d1 = 1'bz, d0 = 1'bz, c = 1'b0;
  wire b1, b0, n1, n0;       // Enabled from time zero
  wire db1, dn0;             // With a delay
  wire w1;                   // With a weaker driver on the net

  bufif1 (b1, d1, 1'b1);
  bufif0 (b0, d1, 1'b0);
  notif1 (n1, d1, 1'b1);
  notif0 (n0, d1, 1'b0);

  bufif1 #2 (db1, d0, c);
  notif0 #2 (dn0, d0, ~c);

  bufif0 (w1, d1, c);
  assign (weak1, weak0) w1 = 1'b1;

  task check(string what, logic exp_b, logic exp_n);
    $display("%0t %s: %b %b %b %b", $time, what, b1, b0, n1, n0);
    if (b1 !== exp_b || b0 !== exp_b || n1 !== exp_n || n0 !== exp_n) begin
      $fatal(1, "%s", what);
    end
  endtask

  initial begin
    #1;
    check("initial z", 1'bx, 1'bx);
    if (w1 !== 1'bx) $fatal(1, "w1 initial %b", w1);
    d1 = 1'b1;
    #1;
    check("1", 1'b1, 1'b0);
    if (w1 !== 1'b1) $fatal(1, "w1 1 %b", w1);
    d1 = 1'bz;
    #1;
    check("1 -> z", 1'bx, 1'bx);
    if (w1 !== 1'bx) $fatal(1, "w1 1 -> z %b", w1);
    d1 = 1'b0;
    #1;
    check("0", 1'b0, 1'b1);
    if (w1 !== 1'b0) $fatal(1, "w1 0 %b", w1);
    d1 = 1'bz;
    #1;
    check("0 -> z", 1'bx, 1'bx);
    if (w1 !== 1'bx) $fatal(1, "w1 0 -> z %b", w1);
    d1 = 1'bx;
    #1;
    check("x", 1'bx, 1'bx);

    // Disabled: no drive, the weak driver wins
    c = 1'b1;
    d1 = 1'bz;
    #1;
    if (w1 !== 1'b1) $fatal(1, "w1 disabled %b", w1);
    $display("%0t disabled: %b %b", $time, db1, dn0);
    if (db1 !== 1'bz || dn0 !== 1'bz) $fatal(1, "delay disabled");

    // Enabled with z data and a delay
    #3;
    $display("%0t delay z: %b %b", $time, db1, dn0);
    if (db1 !== 1'bx || dn0 !== 1'bx) $fatal(1, "delay z");
    d0 = 1'b1;
    #3;
    if (db1 !== 1'b1 || dn0 !== 1'b0) $fatal(1, "delay 1");
    d0 = 1'bz;
    #3;
    $display("%0t delay 1 -> z: %b %b", $time, db1, dn0);
    if (db1 !== 1'bx || dn0 !== 1'bx) $fatal(1, "delay 1 -> z");

    $display("PASSED");
  end
endmodule
