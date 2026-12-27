// Wide enum auto-increment carry and INT64_MIN constant representation.
module compat0321_number1;

  typedef enum bit [64:0] {
    A = 65'h1_ffff_ffff_ffff_ffff,
    B,
    C
  } e_t;

  localparam longint LMIN = -64'sd9223372036854775808;
  localparam logic [63:0] MIN64 = 64'h8000_0000_0000_0000;

  initial begin
    if (B !== 65'h2_0000_0000_0000_0000) $fatal(1, "B=%h", B);
    if (C !== 65'h2_0000_0000_0000_0001) $fatal(1, "C=%h", C);
    if ($bits(LMIN) != 64) $fatal(1, "LMIN bits=%0d", $bits(LMIN));
    if (LMIN !== -64'sd9223372036854775808) $fatal(1, "LMIN=%0d", LMIN);
    if (MIN64 !== 64'h8000_0000_0000_0000) $fatal(1, "MIN64=%h", MIN64);
    $display("PASSED");
    $finish;
  end

endmodule
