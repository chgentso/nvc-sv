`timescale 1ns/1ns

// Focused test for --sv-engine=core write-site dirty marking with --wave:
// exercises >64-bit (128-bit and 193-bit) multi-word nets, partial bit/part
// selects, NBA deferred writes, X/Z transitions (2s <-> 4s bail and clear),
// latches, async reset, shared multi-instance units (smap), boundary/external
// writes, force/release, and t=0 initialization.
module wdirty_leaf #(parameter int W = 8) (
  input  logic         clk,
  input  logic         rst,
  input  logic         en,
  input  logic [W-1:0] d,
  output logic [W-1:0] q,
  output logic [W-1:0] q_inv,
  output logic         par
);
  logic [W-1:0] r;
  logic [W-1:0] lt;
  wire  [W-1:0] mix = r ^ {d[W-2:0], d[W-1]};
  always_ff @(posedge clk or posedge rst) begin
    if (rst) r <= '0;
    else     r <= d ^ {{(W-1){1'b0}}, en};
  end
  always_latch begin
    if (en) lt = mix;
  end
  assign q     = r ^ lt;
  assign q_inv = ~q;
  assign par   = ^mix;
endmodule

module wdirty_dut (
  input  logic         clk,
  input  logic         rst,
  input  logic         en,
  input  logic [192:0] din_w,
  input  logic [31:0]  din_s,
  output logic [192:0] dout_w,
  output logic [31:0]  dout_s,
  output logic [7:0]   dout_p
);
  logic [127:0] w128;
  logic [192:0] w193;
  logic [192:0] w193_c;
  wire  [7:0]   q0, q1, q2, q3;
  wire  [7:0]   qi0, qi1, qi2, qi3;
  wire  [3:0]   par;

  // Four identical leaf instances to exercise shared (smap) compiled units
  wdirty_leaf #(8) u0(.clk, .rst, .en, .d(din_s[7:0]),   .q(q0), .q_inv(qi0), .par(par[0]));
  wdirty_leaf #(8) u1(.clk, .rst, .en, .d(din_s[15:8]),  .q(q1), .q_inv(qi1), .par(par[1]));
  wdirty_leaf #(8) u2(.clk, .rst, .en, .d(din_s[23:16]), .q(q2), .q_inv(qi2), .par(par[2]));
  wdirty_leaf #(8) u3(.clk, .rst, .en, .d(din_s[31:24]), .q(q3), .q_inv(qi3), .par(par[3]));

  // Multi-word (>64-bit) FF bank + partial word updates
  always_ff @(posedge clk or posedge rst) begin
    if (rst) begin
      w128 <= '0;
      w193 <= '0;
    end else begin
      if (en) begin
        // Sometimes touch only upper word (>64), sometimes only middle/low word
        if (din_s[0])      w128[127:64] <= w128[127:64] ^ din_w[127:64];
        else if (din_s[1]) w128[63:0]   <= w128[63:0]   ^ din_w[63:0];
        else               w128         <= {w128[111:0], din_s[15:0]};
      end
      w193 <= {w193[192:128] ^ din_w[192:128],
               w193[127:64]  ^ (en ? din_w[127:64] : 64'h0),
               w193[63:0]    ^ din_w[63:0]};
    end
  end

  // Combinational multi-word chain with partial bit/part selects & X/Z propagation
  always_comb begin
    w193_c = '0;
    w193_c[63:0]    = w193[63:0]    ^ w128[63:0];
    w193_c[127:64]  = w193[127:64]  ^ w128[127:64];
    w193_c[192:128] = w193[192:128] ^ {57'h0, q3};
    w193_c[100]     = din_w[100] ^ par[0];
    w193_c[140:133] = q0 ^ qi1;
  end

  wire [15:0] split_bus = {q1, q2};
  wire [7:0]  part_sel  = split_bus[11:4] ^ {par, qi0[3:0]};

  // Memory to ensure mem dirty tracking still integrates with wdirty flush
  logic [15:0] mem [0:7];
  logic [15:0] mrd;
  always_ff @(posedge clk) begin
    if (en)
      mem[din_s[2:0]] <= din_s[15:0];
    mrd <= mem[din_s[5:3]];
  end

  assign dout_w = w193_c;
  assign dout_s = {q3, q2, q1, q0} ^ {16'h0, mrd};
  assign dout_p = part_sel ^ qi2 ^ qi3;
endmodule

module wave_dirty1;
  logic         clk = 0;
  logic         rst = 1;
  logic         en  = 0;
  logic [192:0] din_w = 193'h0;
  logic [31:0]  din_s = 32'h0;
  wire  [192:0] dout_w;
  wire  [31:0]  dout_s;
  wire  [7:0]   dout_p;

  wdirty_dut dut(.*);

  always #5 clk = ~clk;

  initial begin
    // Initial t=0 with reset high, then X/Z, then clean 2-state, then X again
    #12 rst = 0; en = 1;
    din_s = 32'h1234_5678;
    din_w = {65'h1_aaaa_bbbb_cccc_dddd, 64'h0123_4567_89ab_cdef, 64'hfedc_ba98_7654_3210};

    // Only upper word of 193-bit changes
    #10 din_w[192:128] = 65'h0_5555_1111_2222_3333;
    // Only bit 100 (word 1) changes
    #10 din_w[100] = ~din_w[100];
    // Touch din_s[0]=1 to update only upper half of w128
    #10 din_s = 32'h0000_0001;
    // Touch din_s[1]=1 to update only lower half of w128
    #10 din_s = 32'h0000_0002;
    // Latch hold (en = 0)
    #10 en = 0; din_s = 32'ha5a5_5a5a;

    // Force X and Z values through comb/FF/latch paths (2s -> 4s bail)
    #10 en = 1; din_s[7:0] = 8'hxx; din_w[127:64] = 64'hzzzz_0000_xxxx_ffff;
    #10 din_w[192:128] = 65'h1_xxxx_0000_0000_0000;
    #10 din_s = 32'hxxxx_zzzz;

    // Recover back to clean 2-state (triggers zero_slot_ranges_b!)
    #10 din_s = 32'h0f0f_f0f0;
    din_w = {65'h0_0000_0000_0000_0042, 64'h1122_3344_5566_7788, 64'h99aa_bbcc_ddee_ff00};
    #20 en = 0;
    #10 en = 1;

    // Force / release on an internal net inside a shared leaf instance
    force dut.u2.r = 8'h3c;
    #12;
    release dut.u2.r;
    #12;

    // Async reset pulse while running
    rst = 1;
    #10 rst = 0;
    din_s = 32'hdead_beef;
    #20;

    $display("FINAL dout_w=%h dout_s=%h dout_p=%h", dout_w, dout_s, dout_p);
    $finish;
  end
endmodule
