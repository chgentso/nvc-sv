`timescale 1ns/1ns
module wdir5_leaf #(parameter W=4)(input logic clk, input logic [W-1:0] d, output logic [W-1:0] q, input logic b0, output logic o0);
  logic [W-1:0] r; wire [W-1:0] inv = ~r;
  always_ff @(posedge clk) r <= d + {{(W-1){1'b0}}, b0};
  assign q = r; assign o0 = b0 ^ r[0];
endmodule
module wdir5_u(input logic clk, input logic rst, input logic [15:0] din, output logic [15:0] dout);
  logic [15:0] bus; logic [127:0] wide; wire [3:0] ob; wire [3:0] q0, q1; wire [7:0] q8; wire [15:0] qq;
  wdir5_leaf #(4) l0(.clk, .d(bus[3:0]), .q(q0), .b0(bus[7]), .o0(ob[0]));
  wdir5_leaf #(4) l1(.clk, .d(bus[11:8]), .q(qq[7:4]), .b0(wide[100]), .o0(ob[1]));
  wdir5_leaf #(8) l2(.clk, .d({q0,q1}), .q(q8), .b0(bus[7]), .o0(ob[2]));
  wdir5_leaf #(4) l3(.clk, .d(wide[67:64]), .q(qq[3:0]), .b0(wide[3]), .o0(ob[3]));
  wdir5_leaf #(4) l4(.clk, .d(wide[3:0]), .q(qq[11:8]), .b0(1'b1), .o0());
  assign q1 = qq[7:4]; assign qq[15:12] = q8[3:0];
  always_ff @(posedge clk or posedge rst) if (rst) begin bus <= 0; wide <= 0; end
    else begin bus <= din ^ {bus[14:0], bus[15]}; wide <= {wide[111:0], din}; end
  assign dout = bus ^ {q8, q0, ob};
endmodule
module wdir5;
  logic clk = 0, rst = 1; logic [15:0] din = 16'h0001; wire [15:0] dout;
  wdir5_u u(.*);
  always #5 clk = ~clk;
  initial begin #12 rst = 0; din = 16'h1234; #10 din = 16'hx3z1; #10 din = 16'hffff; #20 din = 16'h8001; #10 din = 16'hzzzz; #20 din = 16'h00a5; #38 $finish; end
endmodule
