module svsim_link_const1_child (
  input  wire [3:0] a,
  input  wire [3:0] b,
  input  wire       en,
  output wire [3:0] y
);
  assign y = en ? (a + b) : 4'b0000;
endmodule

module svsim_link_const1;
  reg [2:0] din = 3'b000;
  wire [3:0] y1, y2;

  // Mixed constant+net concat, all-constant concat, and standalone constant
  svsim_link_const1_child u1 (
    .a({1'b0, din}),
    .b({2'b01, {2{1'b0}}}),
    .en(1'b1),
    .y(y1)
  );

  svsim_link_const1_child u2 (
    .a({din[2], 1'b1, din[1:0]}),
    .b(4'b0011),
    .en(1'b1),
    .y(y2)
  );

  initial begin
    #1; $display("d=%b y1=%b y2=%b", din, y1, y2);
    din = 3'b011;
    #1; $display("d=%b y1=%b y2=%b", din, y1, y2);
    din = 3'b101;
    #1; $display("d=%b y1=%b y2=%b", din, y1, y2);
    din = 3'b1x0;
    #1; $display("d=%b y1=%b y2=%b", din, y1, y2);
    din = 3'b111;
    #1; $display("d=%b y1=%b y2=%b", din, y1, y2);
    $finish;
  end
endmodule
