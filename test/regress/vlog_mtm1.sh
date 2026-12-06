set -xe

# --delay=min|typ|max chooses from every min:typ:max expression (IEEE
# 1800-2017 11.11): net, assign, gate and procedural delays, parameters
# and local parameters, and the value of an expression.  The kernel, the
# islands and the fast engine give the same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >mtm1.v <<'EOF2'
`timescale 1ns/1ps
module mtm1;
  parameter P = (3:4:5);
  localparam L = (6:7:8);
  localparam M = L + 1;
  reg a = 0;
  wire y1, y2, y3, y4, y5, y6, y7;
  wire #(1:2:3) n1 = a;
  assign #(10:20:30) y1 = a;
  assign #(10:20:30, 11:21:31) y2 = a;
  buf #(1:2:3) g1 (y3, a);
  and #(4:5:6, 7:8:9) g2 (y4, a, 1'b1);
  assign #P y5 = a;
  assign #L y6 = a;
  assign #M y7 = a;
  reg r = 0;
  integer v = 0;
  reg [(3:4:5):0] w = 0;
  always @(a) begin
    #(2:3:4) r = a;
    v = (10:20:30) + 1;
  end
  always @(n1 or y1 or y2 or y3 or y4 or y5 or y6 or y7 or r or v)
    $display("%0t n1=%b y1=%b y2=%b y3=%b y4=%b y5=%b y6=%b y7=%b r=%b v=%0d",
             $time, n1, y1, y2, y3, y4, y5, y6, y7, r, v);
  initial begin
    $display("w=%0d", $bits(w));
    #100 a = 1;
    #100 a = 0;
    #200 $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^[0-9]+ |^w=' $tag.raw > $tag.txt
}

check() {
  local sel=$1
  nvc --work=wd$sel -a mtm1.v -e --delay=$sel mtm1
  nvc --work=wo$sel -a mtm1.v -e --rtl-islands=off --delay=$sel mtm1
  nvc --work=wf$sel -a mtm1.v -e --sv-engine=fast --delay=$sel mtm1
  run d nvc --work=wd$sel -r mtm1
  run o nvc --work=wo$sel -r mtm1
  run f nvc --work=wf$sel -r mtm1
  diff -u gold_$sel.txt o.txt
  diff -u o.txt d.txt
  diff -u o.txt f.txt
}
cat >gold_min.txt <<'EOF2'
w=4
1000 n1=0 y1=z y2=z y3=0 y4=x y5=z y6=z y7=z r=0 v=0
3000 n1=0 y1=z y2=z y3=0 y4=x y5=0 y6=z y7=z r=0 v=0
6000 n1=0 y1=z y2=z y3=0 y4=x y5=0 y6=0 y7=z r=0 v=0
7000 n1=0 y1=z y2=z y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
10000 n1=0 y1=0 y2=z y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
11000 n1=0 y1=0 y2=0 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
101000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=0 y6=0 y7=0 r=0 v=0
102000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=0 y6=0 y7=0 r=1 v=11
103000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=1 y6=0 y7=0 r=1 v=11
104000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=0 y7=0 r=1 v=11
106000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=1 y7=0 r=1 v=11
107000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=1 y7=1 r=1 v=11
110000 n1=1 y1=1 y2=1 y3=1 y4=1 y5=1 y6=1 y7=1 r=1 v=11
201000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=1 y6=1 y7=1 r=1 v=11
202000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=1 y6=1 y7=1 r=0 v=11
203000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=0 y6=1 y7=1 r=0 v=11
206000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=0 y6=0 y7=1 r=0 v=11
207000 n1=0 y1=1 y2=1 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=11
210000 n1=0 y1=0 y2=1 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=11
211000 n1=0 y1=0 y2=0 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=11
EOF2
cat >gold_typ.txt <<'EOF2'
w=5
2000 n1=0 y1=z y2=z y3=0 y4=x y5=z y6=z y7=z r=0 v=0
4000 n1=0 y1=z y2=z y3=0 y4=x y5=0 y6=z y7=z r=0 v=0
7000 n1=0 y1=z y2=z y3=0 y4=x y5=0 y6=0 y7=z r=0 v=0
8000 n1=0 y1=z y2=z y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
20000 n1=0 y1=0 y2=z y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
21000 n1=0 y1=0 y2=0 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
102000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=0 y6=0 y7=0 r=0 v=0
103000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=0 y6=0 y7=0 r=1 v=21
104000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=1 y6=0 y7=0 r=1 v=21
105000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=0 y7=0 r=1 v=21
107000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=1 y7=0 r=1 v=21
108000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=1 y7=1 r=1 v=21
120000 n1=1 y1=1 y2=1 y3=1 y4=1 y5=1 y6=1 y7=1 r=1 v=21
202000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=1 y6=1 y7=1 r=1 v=21
203000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=1 y6=1 y7=1 r=0 v=21
204000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=0 y6=1 y7=1 r=0 v=21
207000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=0 y6=0 y7=1 r=0 v=21
208000 n1=0 y1=1 y2=1 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=21
220000 n1=0 y1=0 y2=1 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=21
221000 n1=0 y1=0 y2=0 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=21
EOF2
cat >gold_max.txt <<'EOF2'
w=6
3000 n1=0 y1=z y2=z y3=0 y4=x y5=z y6=z y7=z r=0 v=0
5000 n1=0 y1=z y2=z y3=0 y4=x y5=0 y6=z y7=z r=0 v=0
8000 n1=0 y1=z y2=z y3=0 y4=x y5=0 y6=0 y7=z r=0 v=0
9000 n1=0 y1=z y2=z y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
30000 n1=0 y1=0 y2=z y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
31000 n1=0 y1=0 y2=0 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=0
103000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=0 y6=0 y7=0 r=0 v=0
104000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=0 y6=0 y7=0 r=1 v=31
105000 n1=1 y1=0 y2=0 y3=1 y4=0 y5=1 y6=0 y7=0 r=1 v=31
106000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=0 y7=0 r=1 v=31
108000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=1 y7=0 r=1 v=31
109000 n1=1 y1=0 y2=0 y3=1 y4=1 y5=1 y6=1 y7=1 r=1 v=31
130000 n1=1 y1=1 y2=1 y3=1 y4=1 y5=1 y6=1 y7=1 r=1 v=31
203000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=1 y6=1 y7=1 r=1 v=31
204000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=1 y6=1 y7=1 r=0 v=31
205000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=0 y6=1 y7=1 r=0 v=31
208000 n1=0 y1=1 y2=1 y3=0 y4=1 y5=0 y6=0 y7=1 r=0 v=31
209000 n1=0 y1=1 y2=1 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=31
230000 n1=0 y1=0 y2=1 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=31
231000 n1=0 y1=0 y2=0 y3=0 y4=0 y5=0 y6=0 y7=0 r=0 v=31
EOF2

check min
check typ
check max
