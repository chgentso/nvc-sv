// Memories of --sv-engine=fast: a RAM written by a flip-flop cone with
// byte enables, writes with an unknown or out-of-range address (ignored),
// reads through a continuous assignment and a flip-flop (unknown or
// out-of-range address reads x), an uninitialised element, a ROM that an
// initial block loads with $readmemh, a RAM the testbench loads with
// $readmemh through a hierarchical name, and two writes of one element on
// one edge.  Compared with --rtl-islands=off.

module m_ram(input logic clk, input logic we, input logic [1:0] be,
             input logic [4:0] waddr, input logic [15:0] wdata,
             input logic [4:0] raddr, output logic [15:0] rdata,
             output logic [15:0] rdata_q, output logic [15:0] rdata_hi);
  logic [15:0] mem [0:23];             // Addresses 24..31 are out of range

  always_ff @(posedge clk)
    if (we) begin
      if (be[0]) mem[waddr][7:0] <= wdata[7:0];
      if (be[1]) mem[waddr][15:8] <= wdata[15:8];
    end

  assign rdata = mem[raddr];
  always_ff @(posedge clk) rdata_q <= mem[raddr];
  assign rdata_hi = mem[23];
endmodule

module m_rom(input logic clk, input logic [2:0] a, output logic [7:0] q);
  logic [7:0] rom [8];
  initial #1 $readmemh("svsim_mem1_rom.txt", rom);
  always_ff @(posedge clk) q <= rom[a] ^ rom[~a];
endmodule

module m_tb_ram(input logic clk, input logic [2:0] a, output logic [7:0] q,
                output logic [7:0] q2);
  logic [7:0] m [8];                   // Loaded by the testbench
  logic [7:0] m2 [8];
  always_ff @(posedge clk) q <= m[a];
  always_ff @(posedge clk) begin       // Two writes of one element
    m2[a] <= q;
    m2[a] <= q + 8'd1;
  end
  assign q2 = m2[a - 3'd1];
endmodule

module svsim_mem1;
  logic clk = 0, we = 0;
  logic [1:0] be = 2'b11;
  logic [4:0] waddr = 0, raddr = 0;
  logic [15:0] wdata = 16'h1234;
  logic [2:0] a = 0;
  wire [15:0] rdata, rdata_q, rdata_hi;
  wire [7:0] rq, tq, tq2;
  int f;

  m_ram ram(.*);
  m_rom rom(.clk, .a, .q(rq));
  m_tb_ram tbr(.clk, .a, .q(tq), .q2(tq2));

  initial begin
    f = $fopen("svsim_mem1_rom.txt", "w");
    $fwrite(f, "11 22 33 44\n55 66 77 88\n");
    $fclose(f);
    f = $fopen("svsim_mem1_tb.txt", "w");
    $fwrite(f, "a0 a1 a2 a3 a4 a5 a6 a7\n");
    $fclose(f);
    #2 $readmemh("svsim_mem1_tb.txt", tbr.m);
    #1;
    #2 we = 1;
    for (int i = 0; i < 40; i++) begin
      #2 clk = 1;
      #2 clk = 0;
      waddr = waddr + 5'd7;
      raddr = raddr + 5'd3;
      wdata = wdata * 16'd5 + 16'd3;
      be = be + 2'd1;
      a = a + 3'd3;
      if (i == 9) waddr = 5'bx0x01;
      if (i == 10) waddr = 5'd2;
      if (i == 11) raddr = 5'b1x000;
      if (i == 12) raddr = 5'd1;
      if (i == 13) wdata = 16'hx0z1;
      if (i == 14) wdata = 16'h5aa5;
      if (i == 30) we = 0;
    end
    #1 $display("end rdata=%h rdata_q=%h hi=%h rq=%h tq=%h tq2=%h", rdata,
                rdata_q, rdata_hi, rq, tq, tq2);
    for (int i = 0; i < 32; i++) begin
      raddr = i;
      #1 $display("mem[%0d]=%h", i, rdata);
    end
    $finish;
  end

  always @(posedge clk)
    $strobe("%0t wa=%h ra=%h rd=%h rq=%h hi=%h rom=%h tq=%h tq2=%h", $time,
            waddr, raddr, rdata, rdata_q, rdata_hi, rq, tq, tq2);
endmodule
