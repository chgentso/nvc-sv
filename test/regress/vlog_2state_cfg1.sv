// --2state=islands in a design elaborated through a configuration: the
// processes feeding the input port of a child instance are two-state in
// every engine, as without the configuration (vlog_2state_cfg1.sh)
module v2c1_ch (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  logic [3:0] r;
  always_ff @(posedge clk) r <= i0;
  assign o0 = r;
endmodule

module v2c1_alt (input logic clk, input logic [3:0] i0,
                 output logic [3:0] o0);
  assign o0 = ~i0;
endmodule

module v2c1_m (input logic clk, output logic [3:0] o0, output logic [3:0] o1,
               output logic [3:0] o2);
  logic [3:0] u;      // Never written: 0
  logic [3:0] s;
  always_comb s = u + 1;
  v2c1_ch c (.clk(clk), .i0(s), .o0(o0));
  v2c1_sub d (.clk(clk), .i0(s), .o0(o2));
  assign o1 = s;
endmodule

module v2c1_sub (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  assign o0 = i0;
endmodule

module vlog_2state_cfg1;
  logic clk = 0;
  wire [3:0] o0, o1, o2;
  v2c1_m dut (.clk(clk), .o0(o0), .o1(o1), .o2(o2));
  initial begin
    #1 clk = 1;
    #1 clk = 0;
    #1 $display("o0=%b o1=%b o2=%b", o0, o1, o2);
    if (o0 !== 4'b0001 || o1 !== 4'b0001 || o2 !== 4'b1110)
      $display("FAILED");
    else
      $display("PASSED");
    $finish;
  end
endmodule

config v2c1_cfg;
  design work.vlog_2state_cfg1;
  default liblist work;
  cell v2c1_sub use v2c1_alt;
endconfig
