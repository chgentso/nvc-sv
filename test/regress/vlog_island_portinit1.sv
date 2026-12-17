// An SV island driving an all-unknown 4-state value (x/z) or all-zero 2-state
// value to a kernel signal during reset or the first delta cycle at time zero
// updates storage and non-event readers without waking always @(...) blocks
// (IEEE 1800-2017 9.4.2), matching --rtl-islands=off, --sv-engine=fast and
// --sv-engine=core.

`timescale 1ns/1ps

module islt0_plain (output wire o, input wire i0, i1);
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    o_r = 1'b1 | i0 | i1;
endmodule

module islt0_comb_x (output wire o, output logic v, input wire i);
  reg o_r;
  assign o = o_r;
  always_comb begin
    o_r = i ^ 1'b0;
    v = i ^ 1'b0;
  end
endmodule

module islt0_comb_k (output wire o, output logic v, input wire i);
  reg o_r;
  assign o = o_r;
  always_comb begin
    o_r = 1'b0;
    v = i === 1'b1 ? 1'b1 : 1'b0;
  end
endmodule

module islt0_star (output wire o, input wire i);
  reg o_r;
  assign o = o_r;
  always @*
    o_r = i ^ 1'b0;
endmodule

module islt0_unsettled (input logic clk, input logic en, input logic d,
                        output wire o_x, output wire o_k, output logic q);
  logic gclk;
  reg r_x;
  assign gclk = clk & en;   // Clock driven inside island -> unsettled at reset
  assign o_x = r_x;
  assign o_k = 1'b0;
  always_ff @(posedge gclk)
    q <= d;
endmodule

module islt0_2s (output bit b0, output bit b1, input logic i);
  always_comb begin
    b0 = 1'b0;
    b1 = 1'b1;
  end
endmodule

module islt0_vec (output wire [3:0] vx, output wire [3:0] vm, input wire i);
  reg [3:0] rx, rm;
  assign vx = rx;
  assign vm = rm;
  always_comb begin
    rx = {4{i ^ 1'b0}};
    rm = {1'b1, {3{i ^ 1'b0}}};
  end
endmodule

module vlog_island_portinit1;
  wire u;
  reg trig;
  wire op_x, op_k, oc_x, oc_k, os_x, ou_x, ou_k;
  logic vc_x, vc_k, qu, clk = 0, en, d;
  bit b0, b1;
  wire [3:0] vx, vm;
  wire k_zero = 1'b0;

  islt0_plain     u1 (.o(op_x), .i0(u), .i1(trig));
  islt0_plain     u2 (.o(op_k), .i0(u), .i1(k_zero));
  islt0_comb_x    u3 (.o(oc_x), .v(vc_x), .i(u));
  islt0_comb_k    u4 (.o(oc_k), .v(vc_k), .i(u));
  islt0_star      u5 (.o(os_x), .i(trig));
  islt0_unsettled u6 (.clk(clk), .en(en), .d(d), .o_x(ou_x), .o_k(ou_k), .q(qu));
  islt0_2s        u7 (.b0(b0), .b1(b1), .i(u));
  islt0_vec       u8 (.vx(vx), .vm(vm), .i(u));

  // Downstream combinational reader must still observe x (not z)
  logic seen_ou_x;
  always_comb seen_ou_x = (ou_x === 1'bx);

  always @(op_x) $display("%0t op_x=%b", $realtime, op_x);
  always @(op_k) $display("%0t op_k=%b", $realtime, op_k);
  always @(oc_x) $display("%0t oc_x=%b", $realtime, oc_x);
  always @(vc_x) $display("%0t vc_x=%b", $realtime, vc_x);
  always @(oc_k) $display("%0t oc_k=%b", $realtime, oc_k);
  always @(vc_k) $display("%0t vc_k=%b", $realtime, vc_k);
  always @(os_x) $display("%0t os_x=%b", $realtime, os_x);
  always @(ou_x) $display("%0t ou_x=%b", $realtime, ou_x);
  always @(ou_k) $display("%0t ou_k=%b", $realtime, ou_k);
  always @(b0)   $display("%0t b0=%b",   $realtime, b0);
  always @(b1)   $display("%0t b1=%b",   $realtime, b1);
  always @(vx)   $display("%0t vx=%b",   $realtime, vx);
  always @(vm)   $display("%0t vm=%b",   $realtime, vm);

  initial begin
    #1 $display("t1 op_x=%b oc_x=%b os_x=%b ou_x=%b seen=%b vx=%b vm=%b",
                op_x, oc_x, os_x, ou_x, seen_ou_x, vx, vm);
    trig = 1'b1;
    #2 $finish;
  end
endmodule
