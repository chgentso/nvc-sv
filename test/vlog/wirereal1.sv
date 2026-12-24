// Unresolved real nets (wire real / tri real / uwire real) have no
// resolution function and therefore allow at most one continuous driver.
module wirereal1;
  wire real r1;
  assign r1 = 1.0;
  assign r1 = 2.0;        // Error

  wire real r2 = 1.0;
  assign r2 = 2.0;        // Error

  tri real t1;
  assign t1 = 1.0;
  assign t1 = 2.0;        // Error

  uwire real u1;
  assign u1 = 1.0;
  assign u1 = 2.0;        // Error

  wire real ok1;
  assign ok1 = 1.0;       // OK

  wire real ok2 = 1.0;    // OK
  initial begin
    force ok2 = 2.0;      // OK (force is not a continuous driver)
    release ok2;
  end
endmodule
