// Verify IEEE 1800-2023 11.4.13 absolute (+/-) and relative (+%-) tolerance
// value range operators in inside expressions.

module vlog_inside_tol1;
  localparam bit P1 = 5.3 inside { 5.0, [4.0 +/- 2.0] };
  localparam bit P2 = 5.3 inside { 5.0, [7.0 +%- 25] };
  localparam bit P3 = 5   inside { [7 +%- 25] };
  localparam bit P4 = -6  inside { [-7 +%- 25] };
  localparam bit P5 = 3   inside { [7 +/- 3.6] };
  localparam bit P6 = 4   inside { [7 +/- 3.6] };
  localparam bit P7 = 10  inside { [7 +/- 3.6] };
  localparam bit P8 = 11  inside { [7 +/- 3.6] };

  real r;
  int  k;

  initial begin
    if (P1 !== 1'b1 || P2 !== 1'b1 || P3 !== 1'b0 || P4 !== 1'b1
        || P5 !== 1'b0 || P6 !== 1'b1 || P7 !== 1'b1 || P8 !== 1'b0)
      $fatal(1, "localparam mismatch: %b%b%b%b %b%b%b%b",
             P1, P2, P3, P4, P5, P6, P7, P8);

    r = 9.5;
    if (!(r inside { [10.0 +%- 10] }))
      $fatal(1, "runtime +%%- mismatch for 9.5");
    r = 8.5;
    if (r inside { [10.0 +%- 10] })
      $fatal(1, "runtime +%%- mismatch for 8.5");

    k = 12;
    if (!(k inside { [10 +/- 2] }))
      $fatal(1, "runtime +/- mismatch for 12");
    if (k inside { [10 +/- 1] })
      $fatal(1, "runtime +/- mismatch for 12 outside");

    $display("PASSED");
  end
endmodule
