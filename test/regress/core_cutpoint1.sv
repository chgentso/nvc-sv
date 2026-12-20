// Copyright (C) 2026  Christos Gentsos
//
// Statement-level cut points in --sv-engine=core:
//  - FF cell with tri0 external GSR, procedural assign/deassign, and assign #100
//  - FF cell with GSR + async clear assign/deassign
//  - Cell with intra-assignment #delay process alongside sync FF + comb logic
//  - Cell with standalone delayed always #delay process alongside sync FF
`timescale 1ps / 1ps

module cut_gsr_drv;
  reg gsr = 1'b1;
endmodule

module cut_ff #(parameter logic [0:0] INIT = 1'b0) (
  output wire q,
  input  wire clk,
  input  wire ce,
  input  wire rst,
  input  wire d
);
  tri0 gsr_net = cut_gsr_drv.gsr;
  reg  q_reg = INIT;

  assign #100 q = q_reg;

  always @(gsr_net)
    if (gsr_net)
      assign q_reg = INIT;
    else
      deassign q_reg;

  always @(posedge clk)
    if (rst)
      q_reg <= 1'b0;
    else if (ce)
      q_reg <= d;
endmodule

module cut_clr_ff #(parameter logic [0:0] INIT = 1'b0) (
  output wire q,
  input  wire clk,
  input  wire clr,
  input  wire ce,
  input  wire d
);
  tri0 gsr_net = cut_gsr_drv.gsr;
  reg  q_reg = INIT;
  wire clr_in = clr;

  assign #80 q = q_reg;

  always @(gsr_net or clr_in)
    if (gsr_net)
      assign q_reg = INIT;
    else if (clr_in)
      assign q_reg = 1'b0;
    else
      deassign q_reg;

  always @(posedge clk or posedge clr_in)
    if (clr_in)
      q_reg <= 1'b0;
    else if (ce)
      q_reg <= d;
endmodule

module cut_dly_proc (
  input  wire clk,
  input  wire d,
  output wire q_sync,
  output wire q_dly,
  output wire q_comb
);
  reg sync_r = 1'b0;
  reg dly_r;
  reg osc_r;

  always @(posedge clk)
    sync_r <= d;

  always @(posedge clk)
    dly_r <= #30 d;

  always @(posedge clk)
    if (d)
      osc_r <= #50 ~d;
    else
      osc_r <= 1'b0;

  assign q_sync = sync_r;
  assign q_dly  = dly_r;
  assign q_comb = sync_r ^ dly_r ^ osc_r;
endmodule

module cut_dut (
  input  wire       clk,
  input  wire       ce,
  input  wire       rst,
  input  wire       clr,
  input  wire [1:0] din,
  output wire       q0,
  output wire       q1,
  output wire       q_clr,
  output wire       q_sync,
  output wire       q_dly,
  output wire       q_comb,
  output wire       q_xor
);
  cut_ff #(.INIT(1'b0)) u_ff0 (
    .q(q0), .clk(clk), .ce(ce), .rst(rst), .d(din[0])
  );
  cut_ff #(.INIT(1'b1)) u_ff1 (
    .q(q1), .clk(clk), .ce(ce), .rst(rst), .d(din[1])
  );
  cut_clr_ff #(.INIT(1'b1)) u_clr (
    .q(q_clr), .clk(clk), .clr(clr), .ce(ce), .d(din[0])
  );
  cut_dly_proc u_dp (
    .clk(clk), .d(din[0]), .q_sync(q_sync), .q_dly(q_dly), .q_comb(q_comb)
  );
  assign q_xor = q0 ^ q1 ^ q_clr ^ q_comb;
endmodule

module core_cutpoint1;
  reg clk = 1'b0;
  reg ce  = 1'b0;
  reg rst = 1'b0;
  reg clr = 1'b0;
  reg [1:0] din = 2'b00;

  wire q0, q1, q_clr, q_sync, q_dly, q_comb, q_xor;

  cut_dut dut (
    .clk(clk), .ce(ce), .rst(rst), .clr(clr), .din(din),
    .q0(q0), .q1(q1), .q_clr(q_clr),
    .q_sync(q_sync), .q_dly(q_dly), .q_comb(q_comb), .q_xor(q_xor)
  );

  task automatic step_clk(input string tag);
    begin
      #250 clk = 1'b1;
      #50  $display("E %0t %s q0=%b q1=%b qc=%b qs=%b qd=%b qb=%b qx=%b",
                    $time, tag, q0, q1, q_clr, q_sync, q_dly, q_comb, q_xor);
      #200 $display("L %0t %s q0=%b q1=%b qc=%b qs=%b qd=%b qb=%b qx=%b",
                    $time, tag, q0, q1, q_clr, q_sync, q_dly, q_comb, q_xor);
      clk = 1'b0;
      #250;
    end
  endtask

  initial begin
    // Start with GSR=1 (mirrors startup reset)
    #150;
    $display("INIT %0t q0=%b q1=%b qc=%b", $time, q0, q1, q_clr);

    // Clock while GSR=1: q0 must stay 0, q1 and q_clr must stay 1
    ce = 1'b1;
    din = 2'b10;
    step_clk("gsr_hold");

    // Release GSR: outputs retain INIT until next clock edge
    cut_gsr_drv.gsr = 1'b0;
    #150;
    $display("REL %0t q0=%b q1=%b qc=%b", $time, q0, q1, q_clr);

    // Normal clocked operation
    din = 2'b10;
    step_clk("norm1");
    din = 2'b01;
    step_clk("norm2");
    din = 2'b11;
    step_clk("norm3");

    // Sync reset with GSR=0
    rst = 1'b1;
    step_clk("rst1");
    rst = 1'b0;

    // Async clear pulse
    din = 2'b11;
    step_clk("pre_clr");
    #20 clr = 1'b1;
    #120 $display("CLR %0t qc=%b qx=%b", $time, q_clr, q_xor);
    clr = 1'b0;
    step_clk("post_clr");

    // Mid-simulation GSR pulse 1 -> 0 while clocking opposite data
    din = 2'b10;
    cut_gsr_drv.gsr = 1'b1;
    #150 $display("GSR1 %0t q0=%b q1=%b qc=%b qx=%b", $time, q0, q1, q_clr, q_xor);
    step_clk("gsr_mid");
    cut_gsr_drv.gsr = 1'b0;
    #150 $display("GSR0 %0t q0=%b q1=%b qc=%b qx=%b", $time, q0, q1, q_clr, q_xor);
    din = 2'b10;
    step_clk("after_gsr");

    // Disable CE
    ce = 1'b0;
    din = 2'b01;
    step_clk("ce0");

    $display("DONE");
    $finish;
  end
endmodule
