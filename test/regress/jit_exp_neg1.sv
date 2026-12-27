// Test negative constant exponent does not abort or hang during folding
module jit_exp_neg1;
  function automatic int pow_neg(input int b);
    return b ** -2;
  endfunction

  initial begin
    int r1, r2, r3;
    r1 = 2 ** -1;
    r2 = 3 ** -2;
    r3 = pow_neg(2);
    if (r1 !== 0) $fatal(1, "r1=%0d", r1);
    if (r2 !== 0) $fatal(1, "r2=%0d", r2);
    if (r3 !== 0) $fatal(1, "r3=%0d", r3);
    $display("PASSED");
  end
endmodule
