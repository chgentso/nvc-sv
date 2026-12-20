// Test `line directive overrides for `__FILE__ and `__LINE__
module vlog_pp_line1;
  int fail = 0;

  initial begin
`line 100 "virtual_a.sv" 0
    if (`__LINE__ !== 100 || `__FILE__ != "virtual_a.sv") begin
      $display("FAIL1 %s:%0d", `__FILE__, `__LINE__);
      fail = 1;
    end
    if (`__LINE__ !== 104 || `__FILE__ != "virtual_a.sv") begin
      $display("FAIL2 %s:%0d", `__FILE__, `__LINE__);
      fail = 1;
    end
`line 20 "virtual_b.sv" 0
    if (`__LINE__ !== 20 || `__FILE__ != "virtual_b.sv") begin
      $display("FAIL3 %s:%0d", `__FILE__, `__LINE__);
      fail = 1;
    end
    if (fail == 0)
      $display("PASSED");
  end
endmodule
