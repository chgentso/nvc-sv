`timescale 1ns/1ps

// Regression test: an always @ block inside svcore reading a parent net
// fed by a statement-level cut-point delayed assign (assign #d o = i) must
// resolve the net through CORE_OP_NET_RD to the writable cut-point input so
// delayed events (including unchanged Z->Z updates) fire the guard.

module cp_bufd #(parameter integer d = 1000) (output o, input i);
  assign #(d * 0.001) o = i;
endmodule

module cp_lut2 #(parameter [3:0] init = 4'h0) (output o, input i0, i1);
  reg [3:0] init_r = init;
  reg o_r;
  assign o = o_r;
  always @(i0 or i1) begin
    if ((i0 ^ i1) === 1'b0 || (i0 ^ i1) === 1'b1)
      o_r = init_r[{i1, i0}];
    else if (~(|init_r) || &init_r)
      o_r = init_r[0];
    else
      o_r = 1'bx;
  end
endmodule

module cp_dut (output wire out, input wire clk, input wire d);
  wire q_dly, b_dly;
  cp_bufd #(.d(2500)) u_src (.o(q_dly), .i(d));
  cp_bufd #(.d(1000)) u_mid (.o(b_dly), .i(q_dly));
  cp_lut2 #(.init(4'h0)) u_lut (.o(out), .i0(b_dly), .i1(q_dly));
  reg r;
  always @(posedge clk) r <= out;
endmodule

module core_cutpoint_astar;
  reg clk = 0;
  wire d_z;
  wire out;

  cp_dut dut (.out(out), .clk(clk), .d(d_z));

  initial begin
    #500 $display("T=%0t out=%b", $time, out);
    #1000 $display("T=%0t out=%b", $time, out);
    #1500 $display("T=%0t out=%b", $time, out);
    $display("DONE");
    $finish;
  end
endmodule
