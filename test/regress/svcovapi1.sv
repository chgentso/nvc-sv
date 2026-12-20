module svcovapi_dut;
endmodule

module svcovapi1;
  int i, errs = 0;
  real r;
  svcovapi_dut u1();
  svcovapi_dut u2();

  initial begin
    i = $coverage_control(1, 23, 32, $root);
    if (i !== 0) errs++;
    i = $coverage_control(2, 23, 31, "svcovapi_dut");
    if (i !== 0) errs++;
    i = $coverage_control(2, 23, 31, $root.svcovapi1.u1);
    if (i !== 0) errs++;
    i = $coverage_control(3, 23, 32, $root.svcovapi1.u2);
    if (i !== 0) errs++;
    i = $coverage_control(4, 23, 32, "svcovapi_dut");
    if (i !== 0) errs++;
    i = $coverage_get_max(23, 32, "svcovapi_dut");
    if (i !== 0) errs++;
    r = $coverage_get(21, 32, $root.svcovapi1.u1);
    if (r != 0.0) errs++;
    i = $coverage_merge(20, "some_name");
    if (i !== 0) errs++;
    i = $coverage_save(22, "some_name");
    if (i !== 0) errs++;
    $set_coverage_db_name("svcovapi1_missing.db");
    $load_coverage_db("svcovapi1_missing.db");
    r = $get_coverage();
    if (r != 0.0) errs++;
    if (errs == 0)
      $display("PASSED");
    else
      $display("FAILED %0d", errs);
  end
endmodule
