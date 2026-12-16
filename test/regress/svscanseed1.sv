module svscanseed1;
  int code, scanned;
  initial begin
    scanned = 99;
    code = $sscanf("_", "%d", scanned);
    if (code != -1 || scanned != 99) $fatal(1, "FAIL scan1 %0d %0d", code, scanned);
    code = $sscanf("_ ", "%d", scanned);
    if (code != 0 || scanned != 99) $fatal(1, "FAIL scan2 %0d %0d", code, scanned);
    code = $sscanf("1_234", "%d", scanned);
    if (code != 1 || scanned != 1234) $fatal(1, "FAIL scan3 %0d %0d", code, scanned);
    $display("PASSED");
  end
endmodule
