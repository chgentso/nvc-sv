module mixed_port_types1_sub(
  input clk,
  input a_bit,
  input [3:0] v_bit,
  input b_in,
  input integer i_in,
  output y_bit,
  output [3:0] w_bit,
  output integer i_out,
  output real r_out,
  output b_out
);
  reg [3:0] q = 0;
  real r_s = 1.5;
  always @(posedge clk) q <= v_bit;
  assign y_bit = ~a_bit;
  assign w_bit = ~v_bit;
  assign i_out = i_in + 5;
  assign r_out = r_s;
  assign b_out = b_in;
endmodule
