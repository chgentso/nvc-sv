// Verify SystemVerilog wait_order(e1, e2, ...) action_block statement
// (IEEE 1800-2017 15.5.4) for both in-order and out-of-order event sequences.

module vlog_wait_order1;
  event a, b, c;
  int pass_cnt = 0;
  int fail_cnt = 0;

  initial begin
    // In-order trigger sequence: a -> b -> c
    #5 -> a;
    #5 -> b;
    #5 -> c;
    // Out-of-order trigger sequence: c before b
    #10 -> a;
    #5  -> c;
    #5  -> b;
  end

  initial begin
    wait_order(a, b, c)
      pass_cnt = pass_cnt + 1;
    else
      fail_cnt = fail_cnt + 1;

    #1;
    wait_order(a, b, c)
      pass_cnt = pass_cnt + 1;
    else
      fail_cnt = fail_cnt + 1;

    #1;
    if (pass_cnt !== 1 || fail_cnt !== 1)
      $fatal(1, "wait_order mismatch: pass=%0d fail=%0d", pass_cnt, fail_cnt);
    $display("PASSED");
  end
endmodule
