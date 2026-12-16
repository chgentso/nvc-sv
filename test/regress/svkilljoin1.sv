module svkilljoin1;
  bit joined = 0;
  process p;
  initial begin
    fork
      begin
        p = process::self();
        wait (0);
        $fatal(1, "not reached");
      end
      begin
        #2;
        p.kill();
        #5;
      end
    join_any
    joined = 1;
    if ($time != 2) $fatal(1, "FAIL join_any at %0t", $time);
    $display("PASSED");
    $finish;
  end
endmodule
