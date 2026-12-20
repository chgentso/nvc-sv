// Test randsequence single-rule production with zero/nonzero weight
module vlog_rs_single_weight1;
  int count = 0;

  task automatic run_rs(input int w);
    randsequence (main)
      main : leaf := w;
      leaf : { count++; };
    endsequence
  endtask

  initial begin
    run_rs(0);
    if (count != 0) $fatal(1, "w=0 count=%0d", count);
    run_rs(3);
    if (count != 1) $fatal(1, "w=3 count=%0d", count);
    $display("PASSED");
  end
endmodule
