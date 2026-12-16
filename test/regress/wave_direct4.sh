set -e

# A net whose value is set at time zero by an initial block of the engine
# region, and which the kernel signal still holds as x when the dump starts,
# got a time zero event of the kernel signal after the engine had written
# the final value: the dump showed the stale kernel value.  The dump is the
# dump of NVC_WAVE_DIRECT=0.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
export NVC_SV_ENGINE=core

cat >wavedir4.sv <<'SVEOF'
module wavedir4_leaf (
  input logic clk,
  input logic clk2,
  input logic gclk,
  input logic rst,
  input logic i0,
  output logic [45:0] o0);
  logic signed [94:0] r0;
  logic [17:0] r1;
  logic [14:0] mem0 [0:31] = '{default: 15'b100101110110001};
  logic r2;
  logic [14:0] r3;
  logic [30:0] s0;
  logic [9:0] s1;
  logic [62:0] s2;
  logic signed [23:0] s3;
  logic [13:0] s4;
  logic [7:0] r4;
  assign o0 = (24'h000000 ^ r4);
  initial begin : ini0
    r4[7] = 1'b1;
  end
endmodule

module wavedir4_mid (
  input logic clk,
  input logic clk2,
  input logic rst,
  input logic signed [26:0] i0,
  input logic signed [21:0] i1,
  output logic signed [19:0] o0);
  logic [3:0] clkv;
  logic gen_l;
  logic gclk;
  logic [3:0] r0;
  logic signed [31:0] r1;
  logic [65:0] r2;
  logic [7:0] r3;
  logic [14:0] mem0 [0:1];
  logic r4;
  logic [14:0] r5;
  logic [50:0] s0;
  logic [45:0] s1;
  logic signed [16:0] s2;
  logic [1:0] s3;
  logic [19:0] s4;
  logic [3:0] s5;
  logic signed [2:0] s6;
  logic [3:0] s7;
  wavedir4_leaf u0 (
      .clk(clk),
      .clk2(clk2),
      .gclk(gclk),
      .rst(rst),
      .i0(gen_l),
      .o0(s1));
  assign o0 = 31'sb0000000000000000000000000000000;
endmodule
module wavedir4;
  logic clk;
  logic clk2;
  logic rst = 1'b0;
  logic [26:0] i0;
  logic [21:0] i1;
  wire signed [19:0] o0;
  wavedir4_mid dut (
    .clk(clk),
    .clk2(clk2),
    .rst(rst),
    .i0(i0),
    .i1(i1),
    .o0(o0));
  initial begin #1 clk = 1'b0; #9 clk = 1'b1; forever #10 clk = ~clk; end
  initial begin #1 clk2 = 1'b0; #24 clk2 = 1'b1; forever #30 clk2 = ~clk2; end
  initial begin #3 rst = 1'b1; #40 rst = 1'b0; end
  initial begin
    #2 i0 = 27'b100100110111010000001110001;
    @(posedge clk);
    @(posedge clk) i0 <= 27'b100100110111010000001110001;
    @(posedge clk) i0 <= 27'b100100110111010000001110001;
    @(posedge clk) i0 <= 27'b100100110111010000001110001;
  end
  initial begin
    #2 i1 = 22'b1110000011111101100010;
    @(posedge clk);
    @(posedge clk) i1 <= 22'b1110000011111101100010;
    @(posedge clk) i1 <= 22'b1110000011111101100010;
    @(posedge clk) i1 <= 22'b1110000011111101100010;
  end
  initial begin
    #19;
    for (int c = 0; c < 4; c++) begin
      #20;
    end
  end
  initial begin
    #89;
    $finish;
  end
endmodule
SVEOF

norm() {
   fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

nvc -a wavedir4.sv -e wavedir4
NVC_WAVE_DIRECT=0 nvc -r --wave=off.fst wavedir4 >/dev/null 2>&1
NVC_SV_CORE_STATS=1 nvc -r --wave=on.fst wavedir4 >on.txt 2>&1
norm off.fst >off.dump
norm on.fst >on.dump
diff -u off.dump on.dump
grep -q 'wavedir4.dut.s1' off.dump
