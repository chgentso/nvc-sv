module mixed_extcase1_sv(
  output wire signed [31:0] In,
  output wire [2:0] pr3,
  input  wire signed [4:0] abs,
  output wire in
);
  assign In = abs + 32'sd10;
  assign pr3 = abs[2:0];
  assign in = abs[0];
endmodule
