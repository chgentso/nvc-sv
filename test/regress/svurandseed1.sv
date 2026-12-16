module svurandseed1;
  int a, b;
  initial begin
    $urandom(10);
    a = $urandom;
    $urandom(10);
    b = $urandom;
    if (a != b) $fatal(1, "FAIL urandom seed %0d %0d", a, b);
    $display("PASSED");
  end
endmodule
