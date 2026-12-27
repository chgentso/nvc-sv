module svcore_guarded_mem_x1_dut(
  input  logic        clk,
  input  logic        we,
  input  logic        re,
  input  logic [6:0]  waddr,
  input  logic [6:0]  raddr,
  input  logic [31:0] wdata,
  output logic [31:0] rdata,
  output logic [31:0] rdata_and
);
  logic [31:0] mem [0:127];
  logic [31:0] r_q;

  always_ff @(posedge clk) begin
    if (we)
      mem[waddr] <= wdata;
    r_q <= re ? mem[raddr] : 32'h1234_5678;
  end

  assign rdata = r_q;
  assign rdata_and = {32{re}} & mem[raddr];
endmodule

module svcore_guarded_mem_x1;
  logic        clk = 0;
  logic        we = 0, re = 0;
  logic [6:0]  waddr = 0, raddr = 0;
  logic [31:0] wdata = 0;
  logic [31:0] rdata, rdata_and;

  svcore_guarded_mem_x1_dut dut(clk, we, re, waddr, raddr, wdata, rdata, rdata_and);
  always #5 clk = ~clk;

  integer i;
  initial begin
    // 1. Read disabled (re=0) pointing at uninitialized X word -> must be clean
    raddr = 7'd3; re = 0;
    @(posedge clk); #1;
    $display("S1 %h %h", rdata, rdata_and);

    // 2. Read enabled (re=1) on uninitialized X word -> must bail and produce X
    re = 1;
    @(posedge clk); #1;
    $display("S2 %h %h", rdata, rdata_and);

    // 3. Read with re=1'bx -> must bail and produce X-merge
    re = 1'bx;
    @(posedge clk); #1;
    $display("S3 %h %h", rdata, rdata_and);

    // 4. Write all 64 words of block 0 with clean 2-state data -> sets mem_clean
    re = 0; we = 1;
    for (i = 0; i < 64; i = i + 1) begin
      waddr = i[6:0];
      wdata = 32'hA500_0000 | i;
      @(posedge clk);
    end
    we = 0;

    // 5. Read from clean block 0 -> hits mem_clean fast path
    re = 1; raddr = 7'd42;
    @(posedge clk); #1;
    $display("S5 %h %h", rdata, rdata_and);

    // 6. Overwrite one word in block 0 with X -> clears mem_clean bit
    we = 1; waddr = 7'd42; wdata = 32'hDEAD_BEEF ^ 32'h0000_00X0;
    @(posedge clk);
    we = 0; raddr = 7'd42; re = 1;
    @(posedge clk); #1;
    $display("S6 %h %h", rdata, rdata_and);

    // 7. Read disabled again on X word -> must be clean
    re = 0;
    @(posedge clk); #1;
    $display("S7 %h %h", rdata, rdata_and);

    $finish;
  end
endmodule
