typedef int P;
typedef logic [7:0] T;

module m #(
  parameter int P = 5,
  Q = 9,
  T typed_value = 8'ha5,
  T T = 8'h3c
) ();
  initial $display("%0d %0d %h %h %0d", P, Q, typed_value, T, $bits(T));
endmodule

module cmpb_typename4;
  m u ();
endmodule
