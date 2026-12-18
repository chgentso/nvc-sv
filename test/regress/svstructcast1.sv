// Bit-stream cast between a vector and an unpacked structure (IEEE 1800-2017 6.24.3)
module svstructcast1;
  typedef struct { logic [6:0] lo; logic [7:0] hi; } s15_t;
  s15_t x;
  initial begin
    x = s15_t'(15'h2bcd);
    if (x.lo !== 7'h2b || x.hi !== 8'hcd)
      $fatal(1, "mismatch: lo=%h hi=%h", x.lo, x.hi);
    $display("PASSED");
  end
endmodule
