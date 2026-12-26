module mixed_passthrough_reg1_mid (
  input [7:0] a,
  output reg [7:0] y
);
  mixed_passthrough_reg1_leaf inst(.a(a), .y(y));
endmodule
