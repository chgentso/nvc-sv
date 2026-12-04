// --2state=islands with a configuration whose instance clause binds the
// child of one instance of v2c2_m to another module: the processes
// feeding each child are two-state in every engine (vlog_2state_cfg2.sh)
module v2c2_ch (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  logic [3:0] r;
  always_ff @(posedge clk) r <= i0;
  assign o0 = r;
endmodule

module v2c2_alt (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  assign o0 = ~i0;
endmodule

module v2c2_m (input logic clk, output logic [3:0] o0, output logic [3:0] o1);
  logic [3:0] u;      // Never written: 0
  logic [3:0] s;
  always_comb s = u + 1;
  v2c2_ch c (.clk(clk), .i0(s), .o0(o0));
  assign o1 = s;
endmodule

module vlog_2state_cfg2;
  logic clk = 0;
  wire [3:0] a0, a1, b0, b1;
  v2c2_m m1 (.clk(clk), .o0(a0), .o1(a1));
  v2c2_m m2 (.clk(clk), .o0(b0), .o1(b1));
  initial begin
    #1 clk = 1;
    #1 clk = 0;
    #1 $display("a0=%b a1=%b b0=%b b1=%b", a0, a1, b0, b1);
    if (a0 !== 4'b0001 || a1 !== 4'b0001 || b0 !== 4'b1110 || b1 !== 4'b0001)
      $display("FAILED");
    else
      $display("PASSED");
    $finish;
  end
endmodule

config v2c2_cfg;
  design work.vlog_2state_cfg2;
  default liblist work;
  instance vlog_2state_cfg2.m2.c use v2c2_alt;
endconfig
