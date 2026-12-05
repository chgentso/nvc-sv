// --2state=islands with a configuration whose instance clauses bind the
// instances of one instance list to different modules: the processes
// feeding them are two-state in every engine, as in v2c4_ref which
// instantiates the modules directly (vlog_2state_cfg4.sh)
module v2c4_ch (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  logic [3:0] r;
  always_ff @(posedge clk) r <= i0;
  assign o0 = r;
endmodule

module v2c4_alt (input logic clk, input logic [3:0] i0, output logic [3:0] o0);
  assign o0 = ~i0;
endmodule

module v2c4_m (input logic clk, output logic [19:0] o);
  logic [3:0] u;      // Never written: 0
  logic [3:0] s;
  always_comb s = u + 1;
  v2c4_ch c (.clk(clk), .i0(s), .o0(o[3:0])),
          d (.clk(clk), .i0(s), .o0(o[7:4]));
  if (1) begin : g
    v2c4_ch e (.clk(clk), .i0(s), .o0(o[11:8])),
            f (.clk(clk), .i0(s), .o0(o[15:12]));
  end
  assign o[19:16] = s;
endmodule

// What the configuration binds the instances of m1 and m2 to
module v2c4_m1 (input logic clk, output logic [19:0] o);
  logic [3:0] u;
  logic [3:0] s;
  always_comb s = u + 1;
  v2c4_ch c (.clk(clk), .i0(s), .o0(o[3:0]));
  v2c4_alt d (.clk(clk), .i0(s), .o0(o[7:4]));
  if (1) begin : g
    v2c4_ch e (.clk(clk), .i0(s), .o0(o[11:8]));
    v2c4_alt f (.clk(clk), .i0(s), .o0(o[15:12]));
  end
  assign o[19:16] = s;
endmodule

module v2c4_m2 (input logic clk, output logic [19:0] o);
  logic [3:0] u;
  logic [3:0] s;
  always_comb s = u + 1;
  v2c4_alt c (.clk(clk), .i0(s), .o0(o[3:0])),
           d (.clk(clk), .i0(s), .o0(o[7:4]));
  if (1) begin : g
    v2c4_ch e (.clk(clk), .i0(s), .o0(o[11:8])),
            f (.clk(clk), .i0(s), .o0(o[15:12]));
  end
  assign o[19:16] = s;
endmodule

`define V2C4_CHECK \
  initial begin \
    #1 clk = 1; \
    #1 clk = 0; \
    #1 $display("m1=%b m2=%b", o1, o2); \
    if (o1 !== 20'b0001_1110_0001_1110_0001 \
        || o2 !== 20'b0001_0001_0001_1110_1110) \
      $display("FAILED"); \
    else \
      $display("PASSED"); \
    $finish; \
  end

module vlog_2state_cfg4;
  logic clk = 0;
  wire [19:0] o1, o2;
  v2c4_m m1 (.clk(clk), .o(o1));
  v2c4_m m2 (.clk(clk), .o(o2));
  `V2C4_CHECK
endmodule

module v2c4_ref;
  logic clk = 0;
  wire [19:0] o1, o2;
  v2c4_m1 m1 (.clk(clk), .o(o1));
  v2c4_m2 m2 (.clk(clk), .o(o2));
  `V2C4_CHECK
endmodule

config v2c4_cfg;
  design work.vlog_2state_cfg4;
  default liblist work;
  instance vlog_2state_cfg4.m1.d use v2c4_alt;
  instance vlog_2state_cfg4.m1.g.f use v2c4_alt;
  instance vlog_2state_cfg4.m2.c use v2c4_alt;
  instance vlog_2state_cfg4.m2.d use v2c4_alt;
endconfig
