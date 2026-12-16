// wait on the logical negation of a real
module sv_wait_real1;
  real r = 0.0;
  int step = 0;
  initial begin
    #1 r = 1.0;
    #1 r = 0.0;
  end
  initial begin
    wait (!r) step = 1;
    wait (r) begin
      if ($time != 1) $fatal(1, "FAILED: second wait at %0t", $time);
      step = 2;
    end
    wait (!r) begin
      if ($time != 2) $fatal(1, "FAILED: third wait at %0t", $time);
      step = 3;
    end
    if (step != 3 || (r ? 1 : 0)) $fatal(1, "FAILED");
    $display("PASSED");
  end
endmodule
