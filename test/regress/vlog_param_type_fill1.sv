// Fill literal default ('0) on a parameter typed by a dependent type parameter
// keeps its declared width both inside the module and via hierarchical $bits()
module dep_width_m #(
  parameter int W1 = 4,
  parameter int W2 = W1 + 4,
  parameter int W3 = W2 * 2,
  parameter int W4 = W3 + 1,
  parameter type T = logic [W4-1:0],
  parameter T val = '0
) ();
  initial if ($bits(val) != W4) $fatal(1, "local bits=%0d W4=%0d", $bits(val), W4);
endmodule

module vlog_param_type_fill1;
  dep_width_m #(.W1(8), .val(25'h1234567)) u8 ();
  dep_width_m ud ();
  dep_width_m #(.W1(16), .val(41'h123456789AB)) u16 ();

  initial begin
    if ($bits(u8.val) != 25 || u8.val !== 25'h1234567)
      $fatal(1, "u8 mismatch");
    if ($bits(ud.val) != 17 || ud.val !== 17'd0)
      $fatal(1, "ud mismatch: bits=%0d", $bits(ud.val));
    if ($bits(u16.val) != 41 || u16.val !== 41'h123456789AB)
      $fatal(1, "u16 mismatch");
    $display("PASSED");
  end
endmodule
