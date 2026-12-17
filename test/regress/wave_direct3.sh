set -e

# Readers other than the waveform of a net which the core engine feeds
# straight to the dump: hierarchical names in $display, $monitor, force and
# release and assertions of another module (read statically, so the net is
# published), a VHDL entity reading a net through a port, and --threads=2
# (the direct path is off).  Output and dump are those of NVC_WAVE_DIRECT=0.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
export NVC_SV_ENGINE=core

cat >wavedir3.sv <<'SVEOF'
module wavedir3_sub (input clk, input rst);
  logic [7:0] cnt;
  logic [7:0] dbl, trip, quad, quin, sext, sept;
  wire [7:0] nonrd = cnt ^ 8'h55;
  assign dbl = cnt << 1;
  assign trip = cnt + (cnt << 1);
  assign quad = cnt << 2;
  assign quin = cnt + 5;
  assign sext = cnt + 6;
  assign sept = cnt + 7;
  always @(posedge clk or posedge rst)
    if (rst) cnt <= 0; else cnt <= cnt + 1;
endmodule

module wavedir3;
  logic clk = 0, rst = 1;
  wavedir3_sub u (.clk, .rst);
  always #5 clk = ~clk;
  assert property (@(posedge clk) disable iff (rst) u.quin == u.cnt + 5);
  initial begin
    $monitor("mon %0t trip=%0d", $time, u.trip);
    #12 rst = 0;
    #23 $display("disp %0d", u.dbl);
    force u.quad = 8'hee;
    #20 $display("forced quad=%0h", u.quad);
    release u.quad;
    #10 $display("released quad=%0h", u.quad);
    #1 $finish;
  end
endmodule
SVEOF
cat >wavedir3n.sv <<'SVEOF'
module wavedir3n_sub (input clk, input rst, output [7:0] q);
  reg [7:0] cnt;
  wire [7:0] dbl = cnt << 1;
  wire [7:0] sept = cnt + 7;
  assign q = dbl ^ sept;
  always @(posedge clk or posedge rst)
    if (rst) cnt <= 0; else cnt <= cnt + 1;
endmodule
module wavedir3n;
  reg clk = 0, rst = 1;
  wire [7:0] q, w;
  wavedir3n_sub u (.clk, .rst, .q);
  assign w = q + 8'd3;
  wavedir3n_echo e (.d(w), .c(clk));
  always #5 clk = ~clk;
  initial begin #12 rst = 0; #60 $finish; end
endmodule
SVEOF
cat >wavedir3n.vhd <<'VHEOF'
library ieee;
use ieee.std_logic_1164.all;
entity wavedir3n_echo is port (d : in std_logic_vector(7 downto 0); c : in std_logic); end entity;
architecture t of wavedir3n_echo is begin
  process (c) begin
    if rising_edge(c) then report "d=" & to_hstring(d); end if;
  end process;
end architecture;
VHEOF

norm() {
   fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

check() {   # name, top, stdopt, runopts...
   name=$1; top=$2; std=$3; shift 3
   NVC_WAVE_DIRECT=0 nvc $std -r --wave=$name.off.fst "$@" $top >$name.off.txt 2>&1
   NVC_SV_CORE_STATS=1 nvc $std -r --wave=$name.on.fst "$@" $top >$name.on.txt 2>&1
   (grep -v '^SVCORE' $name.off.txt) > ps1.tmp || true
   (grep -v '^SVCORE' $name.on.txt) > ps2.tmp || true
   diff ps1.tmp ps2.tmp
   norm $name.off.fst >$name.off.dump
   norm $name.on.fst >$name.on.dump
   diff -u $name.off.dump $name.on.dump
}

nvc -a wavedir3.sv -e wavedir3
check sv wavedir3 --std=2008
grep -q 'SVCORE-RT: wave direct nets=[1-9]' sv.on.txt
grep -q '^disp 4' sv.on.txt
grep -q '^forced quad=ee' sv.on.txt
grep -q '^released quad=14' sv.on.txt
grep -q 'wavedir3.u.sept' sv.off.dump

# The nets which are read by name stay on the kernel path
grep -q '(kernel path: ' sv.on.txt

nvc --std=2008 -a wavedir3n.sv wavedir3n.vhd -e wavedir3n
check mixed wavedir3n --std=2008
grep -q 'SVCORE-RT: wave direct nets=[1-9]' mixed.on.txt
grep -q 'd=0D' mixed.on.txt

check thr wavedir3n --std=2008 --threads=2
check thr3 wavedir3 --std=2008 --threads=2
