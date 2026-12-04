// A variable has no event when the simulation starts, also when it is
// two-state, starts at 0 with --2state, or is an output port: a flip-flop
// it resets asynchronously keeps its own initial value until a clock edge
// (r5, r6).  A port connection is a continuous assignment (IEEE 1800-2017
// 23.3.3): the net on the other side of a variable which starts with a
// known value has an event then, whether or not the two are collapsed
// into one signal (r1 to r4, r7)
module v2s_sync (input clk, input pad_rst_b, output reg rst_b,
                 output reg rst_b_init = 1'b0, output reg [7:0] r6);
  always @(posedge clk or negedge pad_rst_b)
    if (!pad_rst_b) begin rst_b <= 1'b0; rst_b_init <= 1'b0; end
    else begin rst_b <= 1'b1; rst_b_init <= 1'b1; end
  always @(posedge clk or negedge rst_b_init)
    if (!rst_b_init) r6 <= 8'hff;
    else r6 <= r6;
endmodule

module v2s_reg (input clk, input rst_b, output reg [7:0] r);
  always @(posedge clk or negedge rst_b)
    if (!rst_b) r <= 8'hff;
    else r <= r;
endmodule

// The same through a port of a wrapper on each side (r7)
module v2s_syncw (input clk, input pad, output rb);
  wire       nc_init;
  wire [7:0] nc_r;
  v2s_sync i(clk, pad, rb, nc_init, nc_r);
endmodule

module v2s_regw (input clk, input rb, output [7:0] r);
  v2s_reg i(clk, rb, r);
endmodule

module vlog_2state_start1;
  reg clk = 0, rst = 1;
  wire port_rst_b, port_init_b;
  reg  var_rst_b;
  bit  bit_rst_b;
  wire [7:0] r1, r2, r3, r4, r6, r7;
  wire w7;
  reg  [7:0] r5;

  v2s_sync s(clk, rst, port_rst_b, port_init_b, r6);
  always @(posedge clk or negedge rst)
    if (!rst) begin var_rst_b <= 1'b0; bit_rst_b <= 1'b0; end
    else begin var_rst_b <= 1'b1; bit_rst_b <= 1'b1; end

  v2s_reg u1(clk, port_rst_b, r1);
  v2s_reg u2(clk, port_init_b, r2);
  v2s_reg u3(clk, var_rst_b, r3);
  v2s_reg u4(clk, bit_rst_b, r4);
  v2s_syncw s7(clk, rst, w7);
  v2s_regw u7(clk, w7, r7);

  always @(posedge clk or negedge var_rst_b)
    if (!var_rst_b) r5 <= 8'hff;
    else r5 <= r5;

  initial begin
    #1 $display("r1=%h r2=%h r3=%h r4=%h r5=%h r6=%h r7=%h",
             r1, r2, r3, r4, r5, r6, r7);
    clk = 1;
    #1 $display("r1=%h r2=%h r3=%h r4=%h r5=%h r6=%h r7=%h",
             r1, r2, r3, r4, r5, r6, r7);
    $finish;
  end
endmodule
