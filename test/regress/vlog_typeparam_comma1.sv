// Verify a typed value parameter following a type parameter in a module
// parameter port list is parsed as a value parameter rather than a second
// type parameter (IEEE 1800-2017 6.20.1 / A.2.1.1).

module sub_tp #(parameter type elem_t = int, elem_t init_val = 7) (
  output elem_t out_val
);
  assign out_val = init_val;
endmodule

module sub_tp2 #(parameter type a_t = byte, b_t = shortint, a_t v = 3) (
  output int out_bits,
  output a_t out_v
);
  assign out_bits = $bits(b_t);
  assign out_v = v;
endmodule

module vlog_typeparam_comma1;
  logic [15:0] y1;
  int          y2;
  int          bits2;
  byte         v2;

  sub_tp #(logic [15:0], 16'h1234) u1 (.out_val(y1));
  sub_tp #(.elem_t())              u2 (.out_val(y2));
  sub_tp2                          u3 (.out_bits(bits2), .out_v(v2));

  initial begin
    #1;
    if (y1 !== 16'h1234)
      $fatal(1, "y1 mismatch: %h", y1);
    if (y2 !== 7)
      $fatal(1, "y2 mismatch: %0d", y2);
    if (bits2 !== 16 || v2 !== 3)
      $fatal(1, "u3 mismatch: bits=%0d v=%0d", bits2, v2);
    $display("PASSED");
  end
endmodule
