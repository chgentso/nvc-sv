#!/bin/sh
set -xe

# ICESTORM_RAM + SB_RAM40_4K pattern hosted inside svsim:
#   - dead `if (INIT_FILE != "") $readmemh(INIT_FILE, memory);` pruned
#   - bounded `for` loop initializing unpacked `reg [15:0] memory [0:255]`
#     from INIT_0..INIT_F parameters
#   - pure pull-down/pull-up + xor-const port-map wrappers (pd/pu) lowered
#     as transformed svsim input port links
#   - specify (RCLK => RDATA_i) IOPATHs adopted without ejecting the RAM
#   - separate instance with non-empty INIT_FILE still runs $readmemh soundly

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >init_data.hex <<'EOFHEX'
1111
2222
3333
4444
EOFHEX

cat >icestorm_ram1.sv <<'EOF2'
`timescale 1ns/1ps

module mini_ram40 (
  output [15:0] RDATA,
  input         RCLK,
  input         RCLKE,
  input         RE,
  input  [10:0] RADDR,
  input         WCLK,
  input         WCLKE,
  input         WE,
  input  [10:0] WADDR,
  input  [15:0] MASK,
  input  [15:0] WDATA
);
  parameter WRITE_MODE = 0;
  parameter READ_MODE = 0;
  parameter INIT_0 = 256'h0;
  parameter INIT_1 = 256'h0;
  parameter INIT_2 = 256'h0;
  parameter INIT_3 = 256'h0;
  parameter INIT_FILE = "";

  reg [15:0] RDATA_I;
  assign RDATA = RDATA_I;

  integer i;
  reg [15:0] memory [0:255];

  initial begin
    if (INIT_FILE != "")
      $readmemh(INIT_FILE, memory);
    else
      for (i = 0; i < 16; i = i + 1) begin
        memory[0*16 + i] = INIT_0[16*i +: 16];
        memory[1*16 + i] = INIT_1[16*i +: 16];
        memory[2*16 + i] = INIT_2[16*i +: 16];
        memory[3*16 + i] = INIT_3[16*i +: 16];
      end
  end

  always @(posedge WCLK) begin
    if (WE && WCLKE) begin
      if (!MASK[0])  memory[WADDR[7:0]][0]  <= WDATA[0];
      if (!MASK[1])  memory[WADDR[7:0]][1]  <= WDATA[1];
      if (!MASK[2])  memory[WADDR[7:0]][2]  <= WDATA[2];
      if (!MASK[3])  memory[WADDR[7:0]][3]  <= WDATA[3];
      if (!MASK[4])  memory[WADDR[7:0]][4]  <= WDATA[4];
      if (!MASK[5])  memory[WADDR[7:0]][5]  <= WDATA[5];
      if (!MASK[6])  memory[WADDR[7:0]][6]  <= WDATA[6];
      if (!MASK[7])  memory[WADDR[7:0]][7]  <= WDATA[7];
      if (!MASK[8])  memory[WADDR[7:0]][8]  <= WDATA[8];
      if (!MASK[9])  memory[WADDR[7:0]][9]  <= WDATA[9];
      if (!MASK[10]) memory[WADDR[7:0]][10] <= WDATA[10];
      if (!MASK[11]) memory[WADDR[7:0]][11] <= WDATA[11];
      if (!MASK[12]) memory[WADDR[7:0]][12] <= WDATA[12];
      if (!MASK[13]) memory[WADDR[7:0]][13] <= WDATA[13];
      if (!MASK[14]) memory[WADDR[7:0]][14] <= WDATA[14];
      if (!MASK[15]) memory[WADDR[7:0]][15] <= WDATA[15];
    end
  end

  always @(posedge RCLK) begin
    if (RE && RCLKE)
      RDATA_I <= memory[RADDR[7:0]];
  end
endmodule

module mini_icestorm_ram (
  output RDATA_3, RDATA_2, RDATA_1, RDATA_0,
  output [15:4] RDATA_HI,
  input  RCLK, RCLKE, RE,
  input  [7:0] RADDR,
  input  WCLK, WCLKE, WE,
  input  [7:0] WADDR,
  input  [15:0] MASK,
  input  [15:0] WDATA
);
  parameter NEG_CLK_R = 1'b0;
  parameter NEG_CLK_W = 1'b0;
  parameter INIT_0 = 256'h0;
  parameter INIT_1 = 256'h0;

  function pd;
    input x;
    begin
      pd = (x === 1'bz) ? 1'b0 : x;
    end
  endfunction

  function pu;
    input x;
    begin
      pu = (x === 1'bz) ? 1'b1 : x;
    end
  endfunction

  mini_ram40 #(
    .INIT_0(INIT_0),
    .INIT_1(INIT_1)
  ) RAM (
    .RDATA({RDATA_HI, RDATA_3, RDATA_2, RDATA_1, RDATA_0}),
    .RCLK (pd(RCLK) ^ NEG_CLK_R),
    .RCLKE(pu(RCLKE)),
    .RE   (pd(RE)),
    .RADDR({3'b0, pd(RADDR[7]), pd(RADDR[6]), pd(RADDR[5]), pd(RADDR[4]),
            pd(RADDR[3]), pd(RADDR[2]), pd(RADDR[1]), pd(RADDR[0])}),
    .WCLK (pd(WCLK) ^ NEG_CLK_W),
    .WCLKE(pu(WCLKE)),
    .WE   (pd(WE)),
    .WADDR({3'b0, pd(WADDR[7]), pd(WADDR[6]), pd(WADDR[5]), pd(WADDR[4]),
            pd(WADDR[3]), pd(WADDR[2]), pd(WADDR[1]), pd(WADDR[0])}),
    .MASK ({pd(MASK[15]), pd(MASK[14]), pd(MASK[13]), pd(MASK[12]),
            pd(MASK[11]), pd(MASK[10]), pd(MASK[9]),  pd(MASK[8]),
            pd(MASK[7]),  pd(MASK[6]),  pd(MASK[5]),  pd(MASK[4]),
            pd(MASK[3]),  pd(MASK[2]),  pd(MASK[1]),  pd(MASK[0])}),
    .WDATA({pd(WDATA[15]), pd(WDATA[14]), pd(WDATA[13]), pd(WDATA[12]),
            pd(WDATA[11]), pd(WDATA[10]), pd(WDATA[9]),  pd(WDATA[8]),
            pd(WDATA[7]),  pd(WDATA[6]),  pd(WDATA[5]),  pd(WDATA[4]),
            pd(WDATA[3]),  pd(WDATA[2]),  pd(WDATA[1]),  pd(WDATA[0])})
  );

  specify
    (RCLK => RDATA_0) = (1:1:1, 1:1:1);
    (RCLK => RDATA_1) = (1:1:1, 1:1:1);
    (RCLK => RDATA_2) = (1:1:1, 1:1:1);
    (RCLK => RDATA_3) = (1:1:1, 1:1:1);
    $setuphold(posedge RCLK, posedge RE, 0:0:0, 0:0:0);
    $setuphold(posedge WCLK, posedge WE, 0:0:0, 0:0:0);
  endspecify
endmodule

module mini_sink (
  input  clk,
  input  a0, a1, a2, a3,
  input  b0, b1, b2, b3,
  output reg [3:0] y
);
  always @(posedge clk)
    y <= {a3 ^ b3, a2 ^ b2, a1 ^ b1, a0 ^ b0};
endmodule

module tb;
  reg clk = 1'b0;
  reg we = 1'b0, re = 1'b0;
  reg [7:0] raddr = 8'd0, waddr = 8'd0;
  reg [15:0] mask = 16'h0, wdata = 16'h0;
  wire [15:0] q0, q1, qf;
  wire [3:0] sy;
  wire rclke_z = 1'bz;
  wire wclke_z = 1'bz;

  always #5 clk = ~clk;

  mini_sink u_sink (
    .clk(clk),
    .a0(q0[0]), .a1(q0[1]), .a2(q0[2]), .a3(q0[3]),
    .b0(q1[0]), .b1(q1[1]), .b2(q1[2]), .b3(q1[3]),
    .y(sy)
  );

  mini_icestorm_ram #(
    .NEG_CLK_R(1'b0),
    .NEG_CLK_W(1'b0),
    .INIT_0(256'h0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_a55a_1234_beef),
    .INIT_1(256'h0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_cafe)
  ) u_pos (
    .RDATA_HI(q0[15:4]), .RDATA_3(q0[3]), .RDATA_2(q0[2]),
    .RDATA_1(q0[1]), .RDATA_0(q0[0]),
    .RCLK(clk), .RCLKE(rclke_z), .RE(re), .RADDR(raddr),
    .WCLK(clk), .WCLKE(wclke_z), .WE(we), .WADDR(waddr),
    .MASK(mask), .WDATA(wdata)
  );

  mini_icestorm_ram #(
    .NEG_CLK_R(1'b1),
    .NEG_CLK_W(1'b0),
    .INIT_0(256'h0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_0000_5678_f00d)
  ) u_neg (
    .RDATA_HI(q1[15:4]), .RDATA_3(q1[3]), .RDATA_2(q1[2]),
    .RDATA_1(q1[1]), .RDATA_0(q1[0]),
    .RCLK(clk), .RCLKE(1'b1), .RE(re), .RADDR(raddr),
    .WCLK(clk), .WCLKE(1'b1), .WE(we), .WADDR(waddr),
    .MASK(mask), .WDATA(wdata)
  );

  // Separate instance with non-empty INIT_FILE: must keep $readmemh in kernel
  mini_ram40 #(
    .INIT_FILE("init_data.hex")
  ) u_file (
    .RDATA(qf),
    .RCLK(clk), .RCLKE(1'b1), .RE(re), .RADDR({3'b0, raddr}),
    .WCLK(clk), .WCLKE(1'b1), .WE(1'b0), .WADDR(11'd0),
    .MASK(16'h0), .WDATA(16'h0)
  );

  task automatic step_read(input [7:0] a, input [8*12-1:0] tag);
    begin
      @(negedge clk);
      raddr = a; re = 1'b1; we = 1'b0;
      @(posedge clk);
      #2;
      $display("%0s a=%0d q0=%04x q1=%04x qf=%04x", tag, a, q0, q1, qf);
    end
  endtask

  initial begin
    // Verify initial param values and $readmemh file instance
    step_read(8'd0,  "INIT0");
    step_read(8'd1,  "INIT1");
    step_read(8'd2,  "INIT2");
    step_read(8'd16, "INIT16");

    // Full write and masked write
    @(negedge clk);
    waddr = 8'd0; wdata = 16'h3c3c; mask = 16'h00ff; we = 1'b1; re = 1'b0;
    @(posedge clk);
    @(negedge clk);
    waddr = 8'd1; wdata = 16'habcd; mask = 16'hf00f; we = 1'b1; re = 1'b0;
    @(posedge clk);
    @(negedge clk);
    we = 1'b0;
    step_read(8'd0, "MASK0");
    step_read(8'd1, "MASK1");

    // Check high-Z pull-down/pull-up semantics on clk/enable
    @(negedge clk);
    waddr = 8'd16; wdata = 16'hdead; mask = 16'h0000; we = 1'b1; re = 1'b0;
    @(posedge clk);
    step_read(8'd16, "WR16");

    $display("DONE");
    $finish;
  end
endmodule
EOF2

nodebug() {
  grep -v -e '^\*\* ' -e '^   Initial procedure' -e '^SVSIM' || true
}

nvc --work=w_off --rtl-islands=off -a icestorm_ram1.sv -e tb -r 2>&1 | nodebug > off.txt

nvc --work=w_fast -a icestorm_ram1.sv -e --sv-engine=fast tb
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=w_fast -r tb > fast.raw 2> fast.err
grep -v '^SVSIM' fast.raw | nodebug > fast.txt

diff -u off.txt fast.txt
grep -q 'DONE' off.txt
grep -q 'INIT0 a=0 q0=beef q1=000x qf=1111' off.txt
grep -q 'INIT1 a=1 q0=1234 q1=f00d qf=2222' off.txt
grep -q 'INIT16 a=16 q0=cafe' off.txt
grep -q 'MASK0 a=0 q0=3cef' off.txt
grep -q 'MASK1 a=1 q0=1bc4' off.txt
grep -q 'WORK\.MINI_RAM40#0.*procs=4/4\|W_FAST\.MINI_RAM40#0.*procs=4/4' fast.raw
! grep -q 'MINI_RAM40#0.*multi_driver_target' fast.raw
! grep -q 'MINI_ICESTORM_RAM#0.*expr=[1-9]' fast.raw
grep -q 'MINI_ICESTORM_RAM#0.*link=11' fast.raw
grep -q 'MINI_RAM40#2.*initial=1' fast.raw
grep -q 'adopt total=8 hosted=8' fast.err
