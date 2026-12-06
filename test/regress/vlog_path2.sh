set -xe

# Module path delays of edge sensitive and state dependent paths (IEEE 1800-2017
# 30.4.3, 30.4.4, 30.5.3): the source that changed last selects the path, an
# edge of the clock starts an edge sensitive path, ifnone and unknown
# conditions, parallel paths of vector bits and a full path from a scalar.
# The kernel, the islands and the fast engine give the same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path2.v <<'EOF2'
`timescale 1ns/1ps

// Two sources to one output: the delay is that of the source which changed
// last (30.5.3), the smallest if they changed together
module p_recent (output y, input a, b);
  assign y = a | b;
  specify
    (a => y) = (6, 9);
    (b => y) = (5, 11);
  endspecify
endmodule

// Edge sensitive paths: an edge of the clock starts the path
module p_ddr (output reg q, input clk, d);
  always @(clk) q <= d;
  specify
    (posedge clk => (q : d)) = (5, 7);
    (negedge clk => (q : d)) = (20, 20);
  endspecify
endmodule

// State dependent paths
module p_xor (output out, input a, b);
  xor x1 (out, a, b);
  specify
    specparam noninvrise = 1, noninvfall = 2;
    specparam invertrise = 3, invertfall = 4;
    if (a) (b => out) = (invertrise, invertfall);
    if (b) (a => out) = (invertrise, invertfall);
    if (~a) (b => out) = (noninvrise, noninvfall);
    if (~b) (a => out) = (noninvrise, noninvfall);
  endspecify
endmodule

// ifnone is the path when no condition for the terminals is true, and an
// unknown condition is true
module p_ifn (output y, input a, en);
  assign y = a;
  specify
    if (en) (a => y) = 10;
    ifnone (a => y) = 30;
  endspecify
endmodule

// Parallel paths of the bits of a vector and a full path from a scalar
module p_vec (output [3:0] y, input [3:0] i, input s);
  assign y = ~i ^ {4{s}};
  specify
    (i[0] => y[0]) = 1;
    (i[1] => y[1]) = 2;
    (i[3:2] => y[3:2]) = 3;
    (s *> y) = 7;
  endspecify
endmodule

module path2;
  reg a = 0, b = 0, clk = 0, d = 0, en = 1;
  reg [3:0] i = 4'b0000;
  reg s = 0;
  wire yr, q, o, yi;
  wire [3:0] v;
  p_recent ur (.y(yr), .a(a), .b(b));
  p_ddr    ud (.q(q), .clk(clk), .d(d));
  p_xor    ux (.out(o), .a(a), .b(b));
  p_ifn    ui (.y(yi), .a(a), .en(en));
  p_vec    uv (.y(v), .i(i), .s(s));

  always @(yr) $display("%0.3f recent=%b", $realtime, yr);
  always @(q) $display("%0.3f ddr=%b", $realtime, q);
  always @(o) $display("%0.3f xor=%b", $realtime, o);
  always @(yi) $display("%0.3f ifnone=%b", $realtime, yi);
  always @(v) $display("%0.3f vec=%b", $realtime, v);

  initial begin
    // p_recent and p_xor
    #100 a = 1;
    #100 b = 1;
    #100 a = 0;
    #100 b = 0;
    #100 b = 1;
    #100 a = 1;
    #100 b = 0;
    #100 a = 0;
    #100 {a, b} = 2'b11;
    #100 {a, b} = 2'b00;

    // p_ifn
    #100 a = 1;           // en = 1: 10
    #100 en = 0;
    #100 a = 0;           // ifnone: 30
    #100 en = 1'bx;
    #100 a = 1;           // x is true: 10
    #100 a = 0;
    #100 en = 1;

    // p_vec
    #100 i = 4'b0001;
    #100 i = 4'b0111;
    #100 i = 4'b1000;
    #100 s = 1;           // all bits change after 7
    #100 i = 4'b0000;
    #200 $finish;
  end

  // p_ddr: d changes while the clock is low or high
  initial begin
    #90 d = 1;
    #10 clk = 1;
    #50 clk = 0;
    #10 d = 0;
    #40 clk = 1;
    #10 d = 1;
    #40 clk = 0;
    #10 d = 0;
    #40 clk = 1;
  end
endmodule
EOF2

cat >gold.txt <<'EOF2'
1.000 vec=zzz1
2.000 xor=0
2.000 vec=zz11
3.000 vec=1111
9.000 recent=0
10.000 ifnone=0
20.000 ddr=0
101.000 xor=1
105.000 ddr=1
106.000 recent=1
110.000 ifnone=1
204.000 xor=0
207.000 ddr=0
270.000 ddr=1
303.000 xor=1
307.000 ddr=0
310.000 ifnone=0
402.000 xor=0
411.000 recent=0
501.000 xor=1
505.000 recent=1
604.000 xor=0
610.000 ifnone=1
703.000 xor=1
802.000 xor=0
809.000 recent=0
810.000 ifnone=0
905.000 recent=1
910.000 ifnone=1
1009.000 recent=0
1010.000 ifnone=0
1101.000 xor=1
1106.000 recent=1
1110.000 ifnone=1
1302.000 xor=0
1309.000 recent=0
1330.000 ifnone=0
1501.000 xor=1
1506.000 recent=1
1510.000 ifnone=1
1602.000 xor=0
1609.000 recent=0
1610.000 ifnone=0
1801.000 vec=1110
1902.000 vec=1100
1903.000 vec=1000
2001.000 vec=1001
2002.000 vec=1011
2003.000 vec=0111
2107.000 vec=1000
2203.000 vec=0000
EOF2

# Remove the engine-specific parts of a log so that runs compare per time step
run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wd -a path2.v -e path2
nvc --work=wo -a path2.v -e --rtl-islands=off path2
nvc --work=wf -a path2.v -e --sv-engine=fast path2
run d nvc --work=wd -r path2
run o nvc --work=wo -r path2
run f nvc --work=wf -r path2
diff -u gold.txt o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
