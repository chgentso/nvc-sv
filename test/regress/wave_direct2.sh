set -e

# Wide nets (two and more words, 65 to 300 bits) which only the waveform
# dump reads are fed to it from the core engine.  The dump with
# --include / --exclude, --dump-arrays (memories stay on the kernel path),
# VCD and two-state designs is the dump of NVC_WAVE_DIRECT=0.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
export NVC_SV_ENGINE=core

cat >wavedir2.sv <<'SVEOF'
module wavedir2_cell #(parameter W = 65)
   (input clk, input rst, input [W-1:0] d, output logic [W-1:0] q);
  logic [W-1:0] nxt;
  logic [W-1:0] sh;
  logic [7:0] mem [0:3];
  wire [W-1:0] inv = ~q;
  assign nxt = {q[W-2:0], q[W-1]} ^ d;
  always @(posedge clk or posedge rst)
    if (rst) begin q <= '0; sh <= 1; end
    else begin
      q <= nxt + 1;
      sh <= {sh[W-2:0], sh[W-1]};
      mem[q[1:0]] <= q[7:0];
    end
endmodule

module wavedir2;
  logic clk = 0, rst = 1;
  logic [64:0] d65 = 0;
  logic [129:0] d130 = 0;
  logic [299:0] d300 = 0;
  wire [64:0] q65;
  wire [129:0] q130;
  wire [299:0] q300;
  wavedir2_cell #(65) u65 (.clk, .rst, .d(d65), .q(q65));
  wavedir2_cell #(130) u130 (.clk, .rst, .d(d130), .q(q130));
  wavedir2_cell #(300) u300 (.clk, .rst, .d(d300), .q(q300));
  always #5 clk = ~clk;
  initial begin
    #12 rst = 0;
    #20 d65 = {1'b1, 64'h0123_4567_89ab_cdef};
    d130 = {2'b10, {16{8'hA5}}};
    d300 = {300{1'b1}};
    #20 d130[100] = 1'bx;
    d300[299:290] = 10'bz;
    #40 d65 = 0;
    #1 $display("peek %h", u130.q[129:100]);
    $finish;
  end
endmodule
SVEOF

norm() {
   fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

check() {   # name, options...
   name=$1; shift
   NVC_WAVE_DIRECT=0 nvc -r "$@" --wave=$name.off.fst wavedir2 >$name.off.txt 2>&1
   NVC_SV_CORE_STATS=1 nvc -r "$@" --wave=$name.on.fst wavedir2 >$name.on.txt 2>&1
   norm $name.off.fst >$name.off.dump
   norm $name.on.fst >$name.on.dump
   diff -u $name.off.dump $name.on.dump
}

nvc -a wavedir2.sv -e wavedir2

check plain
grep -q 'SVCORE-RT: wave direct nets=[1-9]' plain.on.txt
grep -q 'wavedir2.q300' plain.off.dump
grep -q 'wavedir2.u130.inv.*x' plain.off.dump
(grep '^peek' plain.off.txt) > ps1.tmp || true
(grep '^peek' plain.on.txt) > ps2.tmp || true
diff ps1.tmp ps2.tmp

check incl --include=':wavedir2:u130:*'
grep -q 'u130' incl.off.dump
! grep -q 'u65' incl.off.dump

check excl --exclude=':wavedir2:u65:*'
check arr --dump-arrays=4
grep -q 'mem' arr.off.dump

# VCD
NVC_WAVE_DIRECT=0 nvc -r --wave=off.vcd --format=vcd wavedir2 >/dev/null 2>&1
nvc -r --wave=on.vcd --format=vcd wavedir2 >/dev/null 2>&1
nv() { sed -e '/^\$date/,/^\$end/d' -e '/^\$version/,/^\$end/d' "$1" | sort; }
(nv off.vcd) > ps1.tmp || true
(nv on.vcd) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

# Two-state
nvc --work=w2 -a wavedir2.sv -e --2state=all wavedir2
NVC_WAVE_DIRECT=0 nvc --work=w2 -r --wave=off2.fst wavedir2 >/dev/null 2>&1
NVC_SV_CORE_STATS=1 nvc --work=w2 -r --wave=on2.fst wavedir2 >on2.txt 2>&1
grep -q 'SVCORE-RT: wave direct nets=[1-9]' on2.txt
(norm off2.fst) > ps1.tmp || true
(norm on2.fst) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
