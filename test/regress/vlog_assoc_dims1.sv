// Test $dimensions on associative arrays
module vlog_assoc_dims1;
  int aa[int];
  int md[][int];
  initial begin
    if ($dimensions(aa) != 2) $fatal(1, "aa=%0d", $dimensions(aa));
    if ($dimensions(md) != 3) $fatal(1, "md=%0d", $dimensions(md));
    $display("PASSED");
  end
endmodule
