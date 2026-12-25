module sram_bank (
  input  logic        clk,
  input  logic        we,
  input  logic [17:0] addr,
  input  logic [7:0]  wdata,
  output logic [7:0]  rdata
);
  // 262144 x 8 = 2 Mbit per bank (>= 512 Kbit floor, < 16 Mbit single default).
  // 16 instances => 32 Mbit aggregate >= 16 Mbit default threshold => sparse.
  logic [7:0] mem [0:262143];

  always_ff @(posedge clk) begin
    if (we)
      mem[addr] <= wdata;
    rdata <= mem[addr];
  end
endmodule

module small_rf (
  input  logic        clk,
  input  logic        we,
  input  logic [11:0] addr,
  input  logic [63:0] wdata,
  output logic [63:0] rdata
);
  // 4096 x 64 = 256 Kbit per instance (< 512 Kbit floor).
  // Even with 32 instances (8 Mbit aggregate), stays dense.
  logic [63:0] rf [0:4095];

  always_ff @(posedge clk) begin
    if (we)
      rf[addr] <= wdata;
    rdata <= rf[addr];
  end
endmodule

module vlog_sparse_banked1;
  logic        clk = 0;
  logic        we = 0;
  logic [17:0] addr = 0;
  logic [7:0]  wdata [0:15];
  logic [7:0]  rdata [0:15];

  logic        rf_we = 0;
  logic [11:0] rf_addr = 0;
  logic [63:0] rf_wdata = 0;
  logic [63:0] rf_rdata [0:31];

  genvar g;
  generate
    for (g = 0; g < 16; g = g + 1) begin : gen_bank
      sram_bank u_bank (
        .clk   (clk),
        .we    (we),
        .addr  (addr),
        .wdata (wdata[g]),
        .rdata (rdata[g])
      );
    end
    for (g = 0; g < 32; g = g + 1) begin : gen_rf
      small_rf u_rf (
        .clk   (clk),
        .we    (rf_we),
        .addr  (rf_addr),
        .wdata (rf_wdata + g),
        .rdata (rf_rdata[g])
      );
    end
  endgenerate

  task automatic tick;
    #5 clk = 1;
    #5 clk = 0;
  endtask

  initial begin
    for (int i = 0; i < 16; i++)
      wdata[i] = 8'hA0 + i;

    we = 1;
    addr = 18'h12345;
    rf_we = 1;
    rf_addr = 12'h055;
    rf_wdata = 64'h0123_4567_89ab_cd00;
    tick();

    we = 0;
    rf_we = 0;
    tick();

    for (int i = 0; i < 16; i++) begin
      if (rdata[i] !== (8'hA0 + i)) begin
        $display("FAIL bank %0d: got=%h exp=%h", i, rdata[i], 8'hA0 + i);
        $fatal(1);
      end
    end
    for (int i = 0; i < 32; i++) begin
      if (rf_rdata[i] !== (64'h0123_4567_89ab_cd00 + i)) begin
        $display("FAIL rf %0d: got=%h", i, rf_rdata[i]);
        $fatal(1);
      end
    end

    $display("PASSED");
    $finish;
  end
endmodule
