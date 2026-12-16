module sub;
  parameter P = 0;
  int p_val = P;
endmodule

module vlog_defparam_mtm;
  sub i ();
  defparam i.P = 1:2:3;

  initial begin
    #1;
    if (i.p_val !== 2) $fatal(1, "P=%0d", i.p_val);
    $display("PASSED");
  end
endmodule
