set -xe

# Implicit and shared delayed signals of negative limits (IEEE 1800-2017
# 31.9.1 examples 2 and 3).  e2 names no delayed signal: implicit ones are
# created, one for CLK although two checks name it.  e3 names them for CLK
# and DATA1 in the first check and the second check on CLK uses the same
# delayed clock.  The delays are CLK 15 (the larger magnitude of -10 and
# -15) and zero for the data signals, so the windows after the edge are
# DATA1 (10, 20) and DATA2 (15, 18) and a violation is detected when the
# later of the delayed clock and the data change happens.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.v <<'EOF2'
`timescale 1ns/1ps

module e2 (input CLK, DATA1, DATA2);
  reg n1 = 0, n2 = 0;
  always @(n1) $display("n1 %0d %m", $realtime * 1000);
  always @(n2) $display("n2 %0d %m", $realtime * 1000);
  specify
    $setuphold(posedge CLK, DATA1, -10, 20, n1);
    $setuphold(posedge CLK, DATA2, -15, 18, n2);
  endspecify
endmodule

module e3 (input CLK, DATA1, DATA2);
  reg n1 = 0, n2 = 0;
  wire del_CLK, del_DATA1;
  always @(n1) $display("n1 %0d %m", $realtime * 1000);
  always @(n2) $display("n2 %0d %m", $realtime * 1000);
  specify
    $setuphold(posedge CLK, DATA1, -10, 20, n1, , , del_CLK, del_DATA1);
    $setuphold(posedge CLK, DATA2, -15, 18, n2);
  endspecify
endmodule

module tchk;
  reg clk = 0, d1 = 0, d2 = 0;
  e2 i2 (clk, d1, d2);
  e3 i3 (clk, d1, d2);

  task at(input real t);
    #(t - $realtime);
  endtask

  initial begin
    // DATA1 changes 12 after the edge, in (10, 20): detected at the
    // delayed edge, 115
    at(100); clk = 1;
    at(112); d1 = 1;
    at(150); clk = 0;
    // DATA2 16 after the edge, in (15, 18): detected at its change, 216
    at(200); clk = 1;
    at(216); d2 = 1;
    at(250); clk = 0;
    // The ends of the windows: DATA2 at 15, DATA1 at 20: no report
    at(300); clk = 1;
    at(315); d2 = 0;
    at(320); d1 = 0;
    at(350); clk = 0;
    // DATA2 17 after the edge: 417
    at(400); clk = 1;
    at(417); d2 = 1;
    at(450); clk = 0;
    at(500); $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^n[0-9] ' $tag.raw | LC_ALL=C sort > $tag.sum
}

nvc --work=wd -a tc.v -e tchk
nvc --work=wo -a tc.v -e --rtl-islands=off tchk
nvc --work=wf -a tc.v -e --sv-engine=fast tchk
run d nvc --work=wd -r tchk
run o nvc --work=wo -r tchk
run f nvc --work=wf -r tchk
diff -u o.sum d.sum
diff -u o.sum f.sum

cat >gold.sum <<'EOF2'
n1 115000 tchk.i2
n1 115000 tchk.i3
n2 216000 tchk.i2
n2 216000 tchk.i3
n2 417000 tchk.i2
n2 417000 tchk.i3
EOF2
diff -u gold.sum o.sum
