// Copyright (C) 2026  Christos Gentsos
//
// Statement-level cut points in --sv-engine=core:
//  - Standalone always #delay oscillator process alongside sync FF + comb
//  - Wide (>64-bit) delayed continuous assign with X/Z propagation
//  - Delayed assign and assign/deassign targeting outputs directly inside a root
//    dut wrapper (no extra parent net)
//  - Multi-bit force/release via procedural assign/deassign with X/Z values
`timescale 1ps / 1ps

module cut2_gsr;
  reg gsr = 1'b0;
endmodule

module cut2_wide_cell (
  input  wire        clk,
  input  wire        rst,
  input  wire [79:0] d_in,
  output wire [79:0] q_dly,
  output wire [79:0] q_fast,
  output wire        osc_out,
  output wire        mix_out
);
  tri0 gsr_net = cut2_gsr.gsr;
  reg [79:0] q_reg = 80'h0;
  reg        osc_r;
  reg        started = 1'b0;

  assign #60 q_dly = q_reg;

  always @(gsr_net)
    if (gsr_net)
      assign q_reg = 80'h1234_5678_9abc_def0_00ff;
    else
      deassign q_reg;

  always @(posedge clk)
    if (rst)
      q_reg <= 80'h0;
    else
      q_reg <= d_in;

  // Standalone delayed process alongside synchronous FF
  always #40 osc_r <= (started ? ~osc_r : 1'b0);

  always @(posedge clk)
    started <= 1'b1;

  assign q_fast  = q_reg;
  assign osc_out = osc_r;
  assign mix_out = (^q_dly) ^ (^q_fast) ^ osc_r;
endmodule

module cut2_dut (
  input  wire        clk,
  input  wire        rst,
  input  wire [79:0] d_in,
  output wire [79:0] q_dly,
  output wire [79:0] q_fast,
  output wire        osc_out,
  output wire        mix_out
);
  cut2_wide_cell u_w (
    .clk(clk), .rst(rst), .d_in(d_in),
    .q_dly(q_dly), .q_fast(q_fast),
    .osc_out(osc_out), .mix_out(mix_out)
  );
endmodule

module core_cutpoint2;
  reg clk = 1'b0;
  reg rst = 1'b0;
  reg [79:0] d_in = 80'h0;

  wire [79:0] q_dly, q_fast;
  wire osc_out, mix_out;

  cut2_dut dut (
    .clk(clk), .rst(rst), .d_in(d_in),
    .q_dly(q_dly), .q_fast(q_fast),
    .osc_out(osc_out), .mix_out(mix_out)
  );

  task automatic tick(input string tag);
    begin
      #100 clk = 1'b1;
      #20  $display("E %0t %s dly=%h fast=%h osc=%b mix=%b",
                    $time, tag, q_dly, q_fast, osc_out, mix_out);
      #80  $display("L %0t %s dly=%h fast=%h osc=%b mix=%b",
                    $time, tag, q_dly, q_fast, osc_out, mix_out);
      clk = 1'b0;
      #100;
    end
  endtask

  initial begin
    #120;
    $display("T0 %0t dly=%h fast=%h osc=%b mix=%b",
             $time, q_dly, q_fast, osc_out, mix_out);

    d_in = 80'ha5a5_0f0f_55aa_33cc_0102;
    tick("w1");

    // X/Z values through FF and delayed assign
    d_in = 80'hxxxx_zzzz_0000_ffff_1010;
    tick("xz");

    // Mid-sim GSR override on 80-bit reg
    cut2_gsr.gsr = 1'b1;
    #100 $display("G1 %0t dly=%h fast=%h osc=%b mix=%b",
                  $time, q_dly, q_fast, osc_out, mix_out);
    d_in = 80'hffff_ffff_ffff_ffff_ffff;
    tick("ghold");
    cut2_gsr.gsr = 1'b0;
    #100 $display("G0 %0t dly=%h fast=%h osc=%b mix=%b",
                  $time, q_dly, q_fast, osc_out, mix_out);
    d_in = 80'h0001_0002_0003_0004_0005;
    tick("after");

    rst = 1'b1;
    tick("rst");

    $display("DONE");
    $finish;
  end
endmodule
