module svcore_tier2_mega1_dut(
  input  logic        clk,
  input  logic        rst,
  input  logic        inj_x,
  input  logic [31:0] din,
  output logic [31:0] dout
);
  logic [31:0] r0, r1, r2, r3;
  logic [31:0] w0, w1, w2, w3;

  assign w0 = r0 ^ din;
  assign w1 = (w0 + r1) ^ 32'h5A5A_A5A5;
  assign w2 = (w1 ^ r2) + (inj_x ? 32'h0000_00X0 : 32'd1);
  assign w3 = w2 + r3;

  always_ff @(posedge clk) begin
    if (rst) begin
      r0 <= 32'h1111_2222;
      r1 <= 32'h3333_4444;
      r2 <= 32'h5555_6666;
      r3 <= 32'h7777_8888;
    end
    else begin
      r0 <= w0;
      r1 <= w1;
      r2 <= w2;
      r3 <= w3;
    end
  end

  assign dout = w3;
endmodule

module svcore_tier2_mega1;
  logic        clk = 0, rst = 1, inj_x = 0;
  logic [31:0] din = 32'd0, dout;
  svcore_tier2_mega1_dut dut(clk, rst, inj_x, din, dout);
  always #5 clk = ~clk;

  integer k;
  initial begin
    @(posedge clk); #1;
    rst = 0;
    // Run 600 cycles so Tier-2 (--jit-tier2=on, thresh=4) builds, compiles, and fires
    for (k = 0; k < 600; k = k + 1) begin
      din = (k * 32'h9E37_79B1) ^ k;
      // Inject X at cycle 500 to test mid-run Tier-2 4-state X bailout & recovery
      inj_x = (k == 500);
      @(posedge clk); #1;
      if (k == 10 || k == 499 || k == 500 || k == 501 || k == 599)
        $display("C%0d %h", k, dout);
      if (k == 501) begin
        rst = 1;
        @(posedge clk); #1;
        rst = 0;
      end
    end
    $finish;
  end
endmodule
