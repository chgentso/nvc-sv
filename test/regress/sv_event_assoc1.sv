// Events held in an associative array: triggering or waiting on a key
// that does not exist creates it
module sv_event_assoc1;
  event e[int];
  event f[string];
  int n = 0, m = 0, k = 0;
  initial begin #1 -> e[3]; #1 -> e[4]; #1 -> f["a"]; end
  initial begin @(e[3]); n++; end
  initial begin @(e[3] or e[4]); m++; @(e[4]); m++; end
  initial begin @(f["a"]); k++; end
  initial begin
    #5;
    if (n != 1 || m != 2 || k != 1) $fatal(1, "FAILED: %0d %0d %0d", n, m, k);
    if (e.num() != 2 || f.num() != 1) $fatal(1, "FAILED: num");
    $display("PASSED");
  end
endmodule
