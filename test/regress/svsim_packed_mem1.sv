// PackedMem unpacked arrays in --sv-engine=fast across widths 1, 8, 13, 16,
// 24, 32, 48, 64 and 72 in 4-state logic and 2-state bit: element NBAs,
// partial bit-select NBAs, whole-array reset loops, combinational ROMs,
// port memories, X/Z element writes and hierarchical testbench reads/writes.

module pm_ram4 #(parameter int W = 8, parameter int N = 5) (
  input  logic         clk,
  input  logic         rst_n,
  input  logic         we,
  input  logic         we_hi,
  input  logic [2:0]   waddr,
  input  logic [W-1:0] wdata,
  input  logic [2:0]   raddr,
  output logic [W-1:0] rdata,
  output logic [W-1:0] qdata
);
  logic [W-1:0] mem [0:N-1];

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      for (int i = 0; i < N; i++)
        mem[i] <= '0;
    end
    else if (we)
      mem[waddr] <= wdata;
    else if (we_hi && W > 4)
      mem[waddr][W-1 -: 4] <= wdata[3:0];
  end

  assign rdata = mem[raddr];
  always_ff @(posedge clk)
    qdata <= mem[raddr];
endmodule

module pm_ram2 #(parameter int W = 8, parameter int N = 5) (
  input  bit           clk,
  input  bit           rst_n,
  input  bit           we,
  input  bit           we_hi,
  input  bit [2:0]     waddr,
  input  bit [W-1:0]   wdata,
  input  bit [2:0]     raddr,
  output bit [W-1:0]   rdata,
  output bit [W-1:0]   qdata
);
  bit [W-1:0] mem [0:N-1];

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      for (int i = 0; i < N; i++)
        mem[i] <= '0;
    end
    else if (we)
      mem[waddr] <= wdata;
    else if (we_hi && W > 4)
      mem[waddr][W-1 -: 4] <= wdata[3:0];
  end

  assign rdata = mem[raddr];
  always_ff @(posedge clk)
    qdata <= mem[raddr];
endmodule

module pm_rom_comb(
  input  logic [1:0]  idx,
  output logic [71:0] q72,
  output bit   [12:0] q13
);
  logic [71:0] rom72 [0:3];
  bit   [12:0] rom13 [0:3];
  initial #1 begin
    $readmemh("svsim_pm_rom72.txt", rom72);
    $readmemh("svsim_pm_rom13.txt", rom13);
  end
  assign q72 = rom72[idx];
  assign q13 = rom13[idx];
endmodule

module pm_port_child(
  input  logic         clk,
  input  logic [15:0]  p_in  [0:3],
  input  logic [15:0]  p_loc [0:3],
  output bit   [23:0]  p_out [0:3]
);
  always_ff @(posedge clk) begin
    for (int i = 0; i < 4; i++)
      p_out[i] <= {p_in[i][7:0], p_loc[i]} ^ {24{1'b0}};
  end
endmodule

module pm_port_wrap(
  input  logic        clk,
  input  logic [15:0] p_in  [0:3],
  output bit   [23:0] p_out [0:3]
);
  logic [15:0] mid [0:3];
  always_ff @(posedge clk) begin
    for (int i = 0; i < 4; i++)
      mid[i] <= p_in[i] + 16'(i + 1);
  end
  pm_port_child child (clk, p_in, mid, p_out);
endmodule

module svsim_packed_mem1;
  logic clk = 0, rst_n = 1, we = 0, we_hi = 0;
  logic [2:0] waddr = 0, raddr = 0;
  logic [71:0] wdata4 = '0;
  bit   [71:0] wdata2 = '0;
  logic [1:0]  ridx = 0;
  logic [15:0] p_in  [0:3];
  bit   [23:0] p_out [0:3];
  wire  [71:0] rom_q72;
  wire  [12:0] rom_q13;

  logic        r4_1, q4_1;
  logic [7:0]  r4_8, q4_8;
  logic [12:0] r4_13, q4_13;
  logic [15:0] r4_16, q4_16;
  logic [23:0] r4_24, q4_24;
  logic [31:0] r4_32, q4_32;
  logic [47:0] r4_48, q4_48;
  logic [63:0] r4_64, q4_64;
  logic [71:0] r4_72, q4_72;

  bit          r2_1, q2_1;
  bit  [7:0]   r2_8, q2_8;
  bit  [12:0]  r2_13, q2_13;
  bit  [15:0]  r2_16, q2_16;
  bit  [23:0]  r2_24, q2_24;
  bit  [31:0]  r2_32, q2_32;
  bit  [47:0]  r2_48, q2_48;
  bit  [63:0]  r2_64, q2_64;
  bit  [71:0]  r2_72, q2_72;

  pm_ram4 #(1,  5) u4_1  (clk, rst_n, we, we_hi, waddr, wdata4[0],    raddr, r4_1,  q4_1);
  pm_ram4 #(8,  5) u4_8  (clk, rst_n, we, we_hi, waddr, wdata4[7:0],  raddr, r4_8,  q4_8);
  pm_ram4 #(13, 3) u4_13 (clk, rst_n, we, we_hi, waddr, wdata4[12:0], raddr, r4_13, q4_13);
  pm_ram4 #(16, 5) u4_16 (clk, rst_n, we, we_hi, waddr, wdata4[15:0], raddr, r4_16, q4_16);
  pm_ram4 #(24, 3) u4_24 (clk, rst_n, we, we_hi, waddr, wdata4[23:0], raddr, r4_24, q4_24);
  pm_ram4 #(32, 5) u4_32 (clk, rst_n, we, we_hi, waddr, wdata4[31:0], raddr, r4_32, q4_32);
  pm_ram4 #(48, 3) u4_48 (clk, rst_n, we, we_hi, waddr, wdata4[47:0], raddr, r4_48, q4_48);
  pm_ram4 #(64, 3) u4_64 (clk, rst_n, we, we_hi, waddr, wdata4[63:0], raddr, r4_64, q4_64);
  pm_ram4 #(72, 3) u4_72 (clk, rst_n, we, we_hi, waddr, wdata4[71:0], raddr, r4_72, q4_72);

  pm_ram2 #(1,  5) u2_1  (clk, rst_n, we, we_hi, waddr, wdata2[0],    raddr, r2_1,  q2_1);
  pm_ram2 #(8,  5) u2_8  (clk, rst_n, we, we_hi, waddr, wdata2[7:0],  raddr, r2_8,  q2_8);
  pm_ram2 #(13, 3) u2_13 (clk, rst_n, we, we_hi, waddr, wdata2[12:0], raddr, r2_13, q2_13);
  pm_ram2 #(16, 5) u2_16 (clk, rst_n, we, we_hi, waddr, wdata2[15:0], raddr, r2_16, q2_16);
  pm_ram2 #(24, 3) u2_24 (clk, rst_n, we, we_hi, waddr, wdata2[23:0], raddr, r2_24, q2_24);
  pm_ram2 #(32, 5) u2_32 (clk, rst_n, we, we_hi, waddr, wdata2[31:0], raddr, r2_32, q2_32);
  pm_ram2 #(48, 3) u2_48 (clk, rst_n, we, we_hi, waddr, wdata2[47:0], raddr, r2_48, q2_48);
  pm_ram2 #(64, 3) u2_64 (clk, rst_n, we, we_hi, waddr, wdata2[63:0], raddr, r2_64, q2_64);
  pm_ram2 #(72, 3) u2_72 (clk, rst_n, we, we_hi, waddr, wdata2[71:0], raddr, r2_72, q2_72);

  pm_rom_comb rom (ridx, rom_q72, rom_q13);
  pm_port_wrap pch (clk, p_in, p_out);

  int f;

  task automatic step_clk;
    #2 clk = 1;
    #2 clk = 0;
  endtask

  task automatic report(input string tag);
    $display("%s w1=%b/%b w8=%h/%h w13=%h/%h w16=%h/%h w24=%h/%h w32=%h/%h w48=%h/%h w64=%h/%h w72=%h/%h q=%h/%h rom=%h/%h p=%h",
             tag, r4_1, r2_1, r4_8, r2_8, r4_13, r2_13, r4_16, r2_16,
             r4_24, r2_24, r4_32, r2_32, r4_48, r2_48, r4_64, r2_64,
             r4_72, r2_72, q4_72, q2_72, rom_q72, rom_q13, p_out[ridx]);
  endtask

  initial begin
    f = $fopen("svsim_pm_rom72.txt", "w");
    $fwrite(f, "123456789abcdef011\nfedcba987654321022\n0a1b2c3d4e5f607182\n55aa33cc996611eeff\n");
    $fclose(f);
    f = $fopen("svsim_pm_rom13.txt", "w");
    $fwrite(f, "1a2b\n0345\n1fff\n0801\n");
    $fclose(f);

    for (int i = 0; i < 4; i++)
      p_in[i] = 16'h1000 + i * 16'h0103;

    // Initial unreset reads (4-state logic starts X, 2-state bit starts 0)
    #2;
    raddr = 3'd1;
    #1 report("init");

    // Whole-array reset loop on all memories
    rst_n = 0;
    step_clk();
    #1 report("after_rst");

    // Normal element NBAs
    rst_n = 1;
    we = 1;
    for (int i = 0; i < 3; i++) begin
      waddr = i[2:0];
      wdata4 = 72'hA5_11223344_55667788 + i * 72'h11_01020304_05060708;
      wdata2 = 72'h5A_88776655_44332211 + i * 72'h09_08070605_04030201;
      raddr = i[2:0];
      ridx = i[1:0];
      step_clk();
      #1 report($sformatf("wr%0d", i));
    end

    // Write X/Z into 4-state arrays at elem 1, while keeping neighbors intact
    waddr = 3'd1;
    wdata4 = 72'hZ1_XX00ZZ11_AABBX0Z1;
    wdata2 = 72'h33_DEAD0000_BEEF1234;
    step_clk();
    raddr = 3'd1;
    #1 report("xz_e1");
    raddr = 3'd0;
    #1 report("chk_e0");
    raddr = 3'd2;
    #1 report("chk_e2");

    // Partial top-nibble NBA (tests slice_words on W=72 and insert on W<=64)
    we = 0;
    we_hi = 1;
    waddr = 3'd2;
    wdata4 = 72'h00_00000000_0000000D;
    wdata2 = 72'h00_00000000_0000000E;
    raddr = 3'd2;
    step_clk();
    #1 report("hi_e2");
    we_hi = 0;

    // Hierarchical TB write and read directly on unpacked memory arrays
    u4_72.mem[0] = 72'hCC_FEDCBA98_76543210;
    u2_13.mem[2] = 13'h12AB;
    raddr = 3'd0;
    ridx = 2'd3;
    #1 report("hier_wr");
    $display("hier_rd u4_13[1]=%h u2_13[2]=%h u4_72[0]=%h",
             u4_13.mem[1], u2_13.mem[2], u4_72.mem[0]);
    $finish;
  end
endmodule
