// --2state=islands with a configuration whose instance clause binds an
// instance in a generate block of v2c3_m: the processes feeding it are
// two-state in every engine, as in v2c3_ref which instantiates the module
// directly (vlog_2state_cfg3.sh)
module v2c3_ch (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  logic [3:0] r;
  always_ff @(posedge clk) r <= i0;
  assign o0 = r;
endmodule

module v2c3_alt (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  assign o0 = ~i0;
endmodule

module v2c3_m (input logic clk, output logic [3:0] o0, output logic [3:0] o1,
               output logic [7:0] o2);
  logic [3:0] u;      // Never written: 0
  logic [3:0] s;
  always_comb s = u + 1;
  if (1) begin : g
    v2c3_ch c (.clk(clk), .i0(s), .o0(o0));   // Instance clause: v2c3_alt
  end
  for (genvar i = 0; i < 2; i++) begin : f
    v2c3_ch d (.clk(clk), .i0(s), .o0(o2[i*4 +: 4]));
  end
  assign o1 = s;
endmodule

module v2c3_m_ref (input logic clk, output logic [3:0] o0,
                   output logic [3:0] o1, output logic [7:0] o2);
  logic [3:0] u;
  logic [3:0] s;
  always_comb s = u + 1;
  if (1) begin : g
    v2c3_alt c (.clk(clk), .i0(s), .o0(o0));
  end
  for (genvar i = 0; i < 2; i++) begin : f
    v2c3_ch d (.clk(clk), .i0(s), .o0(o2[i*4 +: 4]));
  end
  assign o1 = s;
endmodule

`define V2C3_CHECK \
  initial begin \
    #1 clk = 1; \
    #1 clk = 0; \
    #1 $display("o0=%b o1=%b o2=%b o3=%b", o0, o1, o2, o3); \
    if (o0 !== 4'b1110 || o1 !== 4'b0001 || o2 !== 8'b00010001 \
        || o3 !== 4'b1111) \
      $display("FAILED"); \
    else \
      $display("PASSED"); \
    $finish; \
  end

module vlog_2state_cfg3;
  logic clk = 0;
  wire [3:0] o0, o1, o3;
  wire [7:0] o2;
  v2c3_m dut (.clk(clk), .o0(o0), .o1(o1), .o2(o2));
  v2c3_ch d (.clk(clk), .i0(4'b0000), .o0(o3));   // Instance clause: v2c3_alt
  `V2C3_CHECK
endmodule

module v2c3_ref;
  logic clk = 0;
  wire [3:0] o0, o1, o3;
  wire [7:0] o2;
  v2c3_m_ref dut (.clk(clk), .o0(o0), .o1(o1), .o2(o2));
  v2c3_alt d (.clk(clk), .i0(4'b0000), .o0(o3));
  `V2C3_CHECK
endmodule

config v2c3_cfg;
  design work.vlog_2state_cfg3;
  default liblist work;
  instance vlog_2state_cfg3.dut.g.c use v2c3_alt;
  instance vlog_2state_cfg3.d use v2c3_alt;
endconfig
