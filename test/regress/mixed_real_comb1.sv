module mixed_real_comb1_sub(
  input  real a,
  output real y_ac,
  output real y_as
);
  always_comb y_ac = -a + 0.5;
  assign y_as = -a + 0.5;
endmodule
