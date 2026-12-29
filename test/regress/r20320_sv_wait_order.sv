// Regression test for R23-5: wait_order persistent first event, same-delta
// sequential/out-of-order triggers, preceding re-triggers, and disable.

module r20320_sv_wait_order_sub;
  event ev;
  event ev_arr[2];
endmodule

module r20320_sv_wait_order;
  r20320_sv_wait_order_sub u();
  event a, b, c;
  event e1, e2;
  bit clk = 0;
  int r1, r2, r3, r4, r5, r6, r7, r11, r12, disabled_ran, race_ran;
  int clk_wo_ok = 0, clk_wo_fail = 0;

  // BUG-4 regression: always @(posedge clk) wait_order(...) must not corrupt
  // wait_order state when posedge clk fires while blocked inside wait_order.
  always @(posedge clk)
    wait_order(e1, e2) clk_wo_ok++;
    else clk_wo_fail++;

  initial begin
    // 1. First event already persistently triggered at entry
    r1 = 0;
    fork
      begin
        -> a;
        wait_order(a, b) r1 = 1;
        else r1 = -1;
      end
    join_none
    #1 -> b;
    #1;
    if (r1 !== 1)
      $fatal(1, "case1 persistent first event failed: r1=%0d", r1);

    // 2. Single persistently triggered event succeeds immediately
    r2 = 0;
    -> a;
    wait_order(a) r2 = 1;
    else r2 = -1;
    if (r2 !== 1)
      $fatal(1, "case2 single persistent event failed: r2=%0d", r2);

    // 3. Same-delta sequential triggers ->a; ->b; must PASS
    r3 = 0;
    #1;
    fork
      begin
        wait_order(a, b) r3 = 1;
        else r3 = -1;
      end
    join_none
    #1;
    -> a;
    -> b;
    #1;
    if (r3 !== 1)
      $fatal(1, "case3 same-delta ->a; ->b failed: r3=%0d", r3);

    // 4. Same-delta 3-event in-order with preceding re-trigger ->a; ->a; ->b; ->a; ->c;
    r4 = 0;
    fork
      begin
        wait_order(a, b, c) r4 = 1;
        else r4 = -1;
      end
    join_none
    #1;
    -> a;
    -> a;
    -> b;
    -> a;
    -> c;
    #1;
    if (r4 !== 1)
      $fatal(1, "case4 same-delta 3-event re-trigger failed: r4=%0d", r4);

    // 5. Same-delta out-of-order ->b; ->a; must FAIL
    r5 = 0;
    fork
      begin
        wait_order(a, b) r5 = 1;
        else r5 = -1;
      end
    join_none
    #1;
    -> b;
    -> a;
    #1;
    if (r5 !== -1)
      $fatal(1, "case5 same-delta out-of-order failed: r5=%0d", r5);

    // 6. Same-delta 3-event out-of-order ->a; ->c; ->b; must FAIL
    r6 = 0;
    fork
      begin
        wait_order(a, b, c) r6 = 1;
        else r6 = -1;
      end
    join_none
    #1;
    -> a;
    -> c;
    -> b;
    #1;
    if (r6 !== -1)
      $fatal(1, "case6 same-delta ->a; ->c; ->b failed: r6=%0d", r6);

    // 7. Pre-existing ->b before wait_order(a, b) must not cause false failure
    r7 = 0;
    #1;
    -> b;
    fork
      begin
        wait_order(a, b) r7 = 1;
        else r7 = -1;
      end
    join_none
    #1 -> a;
    #1 -> b;
    #1;
    if (r7 !== 1)
      $fatal(1, "case7 pre-existing ->b failed: r7=%0d", r7);

    // 8. Disabling a named block interrupts a suspended wait_order cleanly
    disabled_ran = 0;
    fork
      begin : wo_blk
        wait_order(a, b) disabled_ran = 1;
        else disabled_ran = 2;
        disabled_ran = 3;
      end
      begin
        #1 disable wo_blk;
      end
    join
    #1;
    -> a;
    -> b;
    #1;
    if (disabled_ran !== 0)
      $fatal(1, "case8 disabled wait_order still ran: %0d", disabled_ran);

    // 9. BUG-4: always @(posedge clk) wait_order(e1, e2) survives posedge clk
    // while blocked in wait_order
    #1 clk = 1;
    #1 -> e1;
    #1 clk = 0;
    #1 clk = 1;   // posedge clk while blocked in wait_order!
    #1 -> e2;
    #1;
    if (clk_wo_ok !== 1 || clk_wo_fail !== 0)
      $fatal(1, "case9 always @(posedge clk) wait_order failed: ok=%0d fail=%0d",
             clk_wo_ok, clk_wo_fail);

    // 10. BUG-5: same-delta completion + disable race must free wait_order cleanly
    race_ran = 0;
    fork
      begin : wo_race_blk
        wait_order(a, b) race_ran = 1;
        else race_ran = 2;
        race_ran = 3;
      end
      begin
        #1;
        -> a;
        -> b;
        disable wo_race_blk;
      end
    join
    #1;
    -> a;
    -> b;
    #1;
    if (race_ran !== 0)
      $fatal(1, "case10 same-delta wait_order disable race failed: %0d", race_ran);

    // 11. BUG-3b: hierarchical indexed event array and scalar hierarchical event
    r11 = 0;
    fork
      begin
        wait_order(u.ev_arr[0], b) r11 = 1;
        else r11 = -1;
      end
    join_none
    #1 -> u.ev_arr[0];
    #1 -> b;
    #1;
    if (r11 !== 1)
      $fatal(1, "case11 hierarchical indexed event array failed: r11=%0d", r11);

    r12 = 0;
    fork
      begin
        wait_order(u.ev, b) r12 = 1;
        else r12 = -1;
      end
    join_none
    #1 -> u.ev;
    #1 -> b;
    #1;
    if (r12 !== 1)
      $fatal(1, "case12 hierarchical scalar event failed: r12=%0d", r12);

    $display("PASSED");
    $finish;
  end
endmodule
