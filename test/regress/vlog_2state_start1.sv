// A variable has no event when the simulation starts, also when it is
// two-state, starts at 0 with --2state, or is an output port: a flip-flop
// it resets asynchronously keeps its own initial value until a clock edge
module v2s_sync (input clk, input pad_rst_b, output reg rst_b,
                 output reg rst_b_init = 1'b0);
  always @(posedge clk or negedge pad_rst_b)
    if (!pad_rst_b) begin rst_b <= 1'b0; rst_b_init <= 1'b0; end
    else begin rst_b <= 1'b1; rst_b_init <= 1'b1; end
endmodule

module v2s_reg (input clk, input rst_b, output reg [7:0] r);
  always @(posedge clk or negedge rst_b)
    if (!rst_b) r <= 8'hff;
    else r <= r;
endmodule

module vlog_2state_start1;
  reg clk = 0, rst = 1;
  wire port_rst_b, port_init_b;
  reg  var_rst_b;
  bit  bit_rst_b;
  wire [7:0] r1, r2, r3, r4;

  v2s_sync s(clk, rst, port_rst_b, port_init_b);
  always @(posedge clk or negedge rst)
    if (!rst) begin var_rst_b <= 1'b0; bit_rst_b <= 1'b0; end
    else begin var_rst_b <= 1'b1; bit_rst_b <= 1'b1; end

  v2s_reg u1(clk, port_rst_b, r1);
  v2s_reg u2(clk, port_init_b, r2);
  v2s_reg u3(clk, var_rst_b, r3);
  v2s_reg u4(clk, bit_rst_b, r4);

  initial begin
    #1 $display("r1=%h r2=%h r3=%h r4=%h", r1, r2, r3, r4);
    clk = 1;
    #1 $display("r1=%h r2=%h r3=%h r4=%h", r1, r2, r3, r4);
    $finish;
  end
endmodule
