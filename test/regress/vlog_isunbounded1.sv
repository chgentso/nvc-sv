// Test $isunbounded width and signedness (1-bit unsigned bit)
module vlog_isunbounded1 #(parameter int P = $, parameter int Q = 5);
  initial begin
    if ($bits($isunbounded(P)) != 1) $fatal(1, "bits P");
    if ($isunbounded(P) !== 1'b1) $fatal(1, "val P");
    if ($isunbounded(Q) !== 1'b0) $fatal(1, "val Q");
    $display("PASSED");
  end
endmodule
