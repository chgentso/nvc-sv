set -e

# Nets which only the waveform dump reads are fed to it from the state of
# the core engine instead of being published to their kernel signals.  The
# dump (FST and VCD) of single-word nets of two-state and four-state types,
# of every width up to 64 bits, with x and z values, with ports sharing a
# net with the parent and with a net read by name from outside the region
# is the dump of NVC_WAVE_DIRECT=0.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
export NVC_SV_ENGINE=core

cat >wavedir1.sv <<'SVEOF'
module wavedir1_cell #(parameter W = 8, parameter INC = 1)
   (input clk, input rst, input [W-1:0] d, output logic [W-1:0] q);
  logic [W-1:0] nxt;
  wire odd = ^q;
  bit [7:0] cnt2;
  assign nxt = q + INC[W-1:0] + d;
  always @(posedge clk or posedge rst)
    if (rst) q <= '0;
    else begin
      q <= nxt;
      cnt2 <= cnt2 + 1;
    end
endmodule

module wavedir1_xz (input clk, input [3:0] d, input en, output logic [3:0] q);
  wire [3:0] t = en ? d : 4'bzzzz;
  logic [3:0] m;
  always @(posedge clk) begin
    m <= t;
    q <= m ^ 4'b0101;
  end
endmodule

module wavedir1;
  logic clk = 0, rst = 1;
  logic [3:0] d = 4'b0101;
  logic en = 1;
  logic [32:0] d33 = 0;
  logic [63:0] d64 = 0;
  logic [0:0] d1 = 0;
  wire [0:0] q1;
  wire [2:0] q3;
  wire [32:0] q33;
  wire [63:0] q64;
  wire [3:0] qx;

  wavedir1_cell #(1, 1) u1 (.clk, .rst, .d(d1), .q(q1));
  wavedir1_cell #(3, 3) u3 (.clk, .rst, .d(d[2:0]), .q(q3));
  wavedir1_cell #(33, 5) u33 (.clk, .rst, .d(d33), .q(q33));
  wavedir1_cell #(64, 7) u64 (.clk, .rst, .d(d64), .q(q64));
  wavedir1_xz ux (.clk, .d, .en, .q(qx));

  always #5 clk = ~clk;

  integer seen;
  initial begin
    #12 rst = 0;
    #20 d = 4'bx01z;
    d33 = 33'h1_0000_0001;
    d64 = 64'h8000_0000_0000_0001;
    #10 d = 4'b1100;
    en = 0;
    #10 en = 1; d1 = 1;
    #40 d = 4'b0011;
    // A net read by name from the testbench
    seen = u33.nxt[7:0];
    $display("seen %0d", seen);
    #1 $finish;
  end
endmodule
SVEOF

norm() {
   fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

nvc -a wavedir1.sv -e wavedir1

NVC_WAVE_DIRECT=0 nvc -r --wave=off.fst wavedir1 > off.txt 2>&1
NVC_SV_CORE_STATS=1 nvc -r --wave=on.fst wavedir1 > on.txt 2>&1
NVC_WAVE_DIRECT=0 nvc -r --wave=off.vcd --format=vcd wavedir1 > /dev/null 2>&1
nvc -r --wave=on.vcd --format=vcd wavedir1 > /dev/null 2>&1

grep -q '^seen' off.txt
(grep '^seen' off.txt) > ps1.tmp || true
(grep '^seen' on.txt) > ps2.tmp || true
diff ps1.tmp ps2.tmp

# The core engine ran the design and fed nets to the dump
grep -q 'SVCORE-RT: wave direct nets=[1-9]' on.txt

norm off.fst > off.dump
norm on.fst > on.dump
diff -u off.dump on.dump
grep -q 'wavedir1.q64' off.dump
grep -q 'wavedir1.qx.*x' off.dump
grep -q 'wavedir1.ux.m.*zzzz' off.dump

# VCD: the same changes in the same time steps
norm_vcd() {
   sed -e '/^\$date/,/^\$end/d' -e '/^\$version/,/^\$end/d' "$1"
}
norm_vcd off.vcd | sort > off.vcd.s
norm_vcd on.vcd | sort > on.vcd.s
diff -u off.vcd.s on.vcd.s

# A two-state design: nets of all two-state values
nvc --work=w2 -a wavedir1.sv -e --2state=all wavedir1
NVC_WAVE_DIRECT=0 nvc --work=w2 -r --wave=off2.fst wavedir1 > off2.txt 2>&1
NVC_SV_CORE_STATS=1 nvc --work=w2 -r --wave=on2.fst wavedir1 > on2.txt 2>&1
grep -q 'SVCORE-RT: wave direct nets=[1-9]' on2.txt
norm off2.fst > off2.dump
norm on2.fst > on2.dump
diff -u off2.dump on2.dump
