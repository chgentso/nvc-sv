// Continuous assignments to disjoint slices of one vector whose bounds are
// sums of macro values, which the front end leaves unfolded: under
// --sv-engine=fast each is a cone.  Compared with --rtl-islands=off.

`define MD2_A  13
`define MD2_B  `MD2_A + 64
`define MD2_C  `MD2_B + 6
`define MD2_D  `MD2_C + 1
`define MD2_E  `MD2_D + 32

module md2_dut(input logic [40:0] a, output logic [127:0] y);
  wire [127:0] t;
  assign t[`MD2_E:`MD2_E-31]  = a[31:0];
  assign t[`MD2_D]            = a[32];
  assign t[`MD2_C:`MD2_C-5]   = a[38:33];
  assign t[`MD2_A+1 +: 2]     = a[40:39];
  assign y = t;
endmodule

module svsim_md2;
  logic [40:0] a = 41'h15a5a5a5a5;
  wire [127:0] y;

  md2_dut u(.a, .y);

  initial begin
    #1 $display("%0t y=%h", $time, y);
    a = ~a;
    #1 $display("%0t y=%h", $time, y);
    a[38:33] = 6'h2a;
    #1 $display("%0t y=%h", $time, y);
    $finish;
  end
endmodule
