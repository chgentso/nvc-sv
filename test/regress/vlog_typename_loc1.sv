// Test $typename of array locator methods returning queues of element type
module vlog_typename_loc1;
  int unsigned q[$] = '{3, 1, 2};
  initial begin
    if ($typename(q.min()) != "int unsigned$[$]")
      $fatal(1, "min=%s", $typename(q.min()));
    if ($typename(q.max()) != "int unsigned$[$]")
      $fatal(1, "max=%s", $typename(q.max()));
    if ($typename(q.unique()) != "int unsigned$[$]")
      $fatal(1, "unique=%s", $typename(q.unique()));
    if ($typename(q.find with (item > 1)) != "int unsigned$[$]")
      $fatal(1, "find=%s", $typename(q.find with (item > 1)));
    $display("PASSED");
  end
endmodule
