module mixed_direct_param1_sub #(
  parameter W = 12,
  parameter MODE = "MINI",
  parameter DW = W * 2
)(
  input  [W-1:0]  din,
  output [W-1:0]  dout,
  output [W-1:0]  unused_o,
  output [7:0]    info_o
);
  assign dout = ~din;
  assign unused_o = din;
  assign info_o = (MODE == "MINI") ? DW[7:0] : 8'hFF;
endmodule
