set -xe

# The condition of a state dependent module path may read nets and
# variables of the module as well as its input ports (IEEE 1800-2017
# 30.4.4.1).  The kernel, the islands and the fast engine give the same
# result and --no-specify drops the delays.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >pathloc1.v <<'EOF2'
`timescale 1ns/1ps

// The conditions read a one-bit variable, a net and a vector variable
module lcell (output y, input a, input b);
  reg mode = 0;
  wire en = b;
  reg [1:0] st = 2'b00;
  assign y = a;
  specify
    if (mode) (a => y) = 5;
    if (!mode && en) (a => y) = 3;
    if (st == 2'b11) (a => y) = 7;
    ifnone (a => y) = 1;
  endspecify
  always @(posedge b) mode <= ~mode;
  always @(negedge b) st <= st + 1;
endmodule

module pathloc1;
  reg a = 0, b = 0;
  wire y;
  lcell u (y, a, b);
  always @(y) if ($realtime > 0) $display("%0.3f y=%b", $realtime, y);
  initial begin
    #10 a = 1;          // None of the conditions: 1 ns
    #10 a = 0;
    #10 b = 1;
    #10 a = 1;          // mode: 5 ns
    #10 a = 0;
    #10 b = 0;
    #10 a = 1;          // mode, the state is 2: 5 ns
    #10 b = 1;
    #5 a = 0;           // !mode && en: 3 ns
    #5 b = 0;
    #10 a = 1;          // the state is 3: 7 ns
    #10 b = 1;
    #10 a = 0;          // mode: 5 ns
    #30 $finish;
  end
endmodule
EOF2

cat >gold_def.txt <<'EOF2'
11.000 y=1
21.000 y=0
45.000 y=1
55.000 y=0
75.000 y=1
88.000 y=0
107.000 y=1
125.000 y=0
EOF2

cat >gold_nospec.txt <<'EOF2'
10.000 y=1
20.000 y=0
40.000 y=1
50.000 y=0
70.000 y=1
85.000 y=0
100.000 y=1
120.000 y=0
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^[0-9]+\.[0-9]+ ' $tag.raw > $tag.txt
}

check() {
  local gold=$1 opt=$2
  nvc --work=wd$gold -a pathloc1.v -e $opt pathloc1
  nvc --work=wo$gold -a pathloc1.v -e --rtl-islands=off $opt pathloc1
  nvc --work=wf$gold -a pathloc1.v -e --sv-engine=fast $opt pathloc1
  run d nvc --work=wd$gold -r pathloc1
  run o nvc --work=wo$gold -r pathloc1
  run f nvc --work=wf$gold -r pathloc1
  diff -u gold_$gold.txt o.txt
  diff -u o.txt d.txt
  diff -u o.txt f.txt
}

check def ""
check nospec "--no-specify"
