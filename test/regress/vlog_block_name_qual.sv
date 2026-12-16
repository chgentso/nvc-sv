module vlog_block_name_qual;
  int sum = 0;

  initial begin
    for (int i = 0; i < 3; i++) begin : p_named
      automatic int pj = 0;
      static int ps;
      pj = pj + 1;
      p_named.ps = ps + i;
      if (p_named.pj !== 1) $fatal(1, "pj=%0d", p_named.pj);
      sum += p_named.ps;
    end
    if (sum !== 4) $fatal(1, "sum=%0d", sum);

    fork : f
      automatic int fv = 5;
      begin
        if (f.fv !== 5) $fatal(1, "fv");
        f.fv = 6;
        if (fv !== 6) $fatal(1, "fv2");
      end
    join
    $display("PASSED");
  end
endmodule
