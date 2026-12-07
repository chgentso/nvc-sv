set -xe

# IEEE 1800-2017 30.5.3: a 0-delay path alongside a non-zero path to the same
# output must stay semantically live.  Test isolated, near-simultaneous, and
# simultaneous source changes across scalar and multi-bit full paths in all
# three engines.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path_zero1.v <<'EOF2'
`timescale 1ns/1ps

module p_mix1 (output y, input a, input b);
  assign y = a ^ b;
  specify
    (a => y) = 0;
    (b => y) = (5, 7);
  endspecify
endmodule

module p_mixvec (output [3:0] q, input clk, input rst, input [3:0] d);
  reg [3:0] q_r = 4'b0000;
  assign q = q_r;
  always @(posedge clk or posedge rst)
    if (rst)
      q_r <= 4'b0000;
    else
      q_r <= d;
  specify
    (posedge clk *> (q : d)) = (10, 10);
    (rst *> q) = (0, 0);
  endspecify
endmodule

module path_zero1;
  reg a = 0, b = 0;
  wire y;
  reg clk = 0, rst = 0;
  reg [3:0] d = 4'h5;
  wire [3:0] q;

  p_mix1   u0 (.y(y), .a(a), .b(b));
  p_mixvec u1 (.q(q), .clk(clk), .rst(rst), .d(d));

  always @(y) if ($realtime >= 10) $display("%0.3f y=%b", $realtime, y);
  always @(q) if ($realtime >= 10) $display("%0.3f q=%h", $realtime, q);

  initial begin
    // 1. Only 0-delay source a toggles: immediate
    #100 a = 1;                 // t=100: y -> 1 at 100.000
    // 2. Only non-zero source b toggles: delayed (fall 7)
    #100 b = 1;                 // t=200: y -> 0 at 207.000
    // 3. Near-simultaneous: a toggles at 300 (y->1 at 300), then b toggles at 301 (y->0 at 308)
    #100 a = 0;                 // t=300: y -> 1 at 300.000
    #1   b = 0;                 // t=301: age(b)=0 < age(a)=1 -> b wins! y -> 0 at 308.000
    // 4. Simultaneous tie: a and b both toggle at 400 (a->1, b->1 => y stays 0; test with a=1, b=1 -> a=0, b=0? Need y to change!)
    #99  a = 1;                 // t=400: y -> 1 at 400.000
    #100 begin a = 0; b = 1; end // t=500: y stays 1 (no change)
    // Better simultaneous tie where y changes: use p_mixvec with clk and rst!
    // Vector tests:
    #100 clk = 1;               // t=600: clk only -> q=5 at 610.000
    #50  clk = 0;
    #50  rst = 1;               // t=700: rst only (0-delay) -> q=0 at 700.000
    #50  rst = 0; d = 4'ha;
    #50  clk = 1;               // t=800: q=a at 810.000
    #50  clk = 0; d = 4'h3;
    // Near-simultaneous: rst rises at 900, drops at 900.5, clk rises at 901 -> clk wins (911.000)
    #50  rst = 1;               // t=900: q=0 at 900.000
    #1   begin rst = 0; clk = 1; end // t=901: rst(0-delay) & clk(10) tie at age=0 -> 0-delay wins! q=3 at 901.000
    #50  clk = 0; d = 4'h7;
    // Near-simultaneous without tie: rst=0 at 951, clk=1 at 952 -> clk strictly newer -> q=7 at 962.000
    #1   clk = 1;               // t=952: q=7 at 962.000
    #50  $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wd -a path_zero1.v -e path_zero1
nvc --work=wo -a path_zero1.v -e --rtl-islands=off path_zero1
nvc --work=wf -a path_zero1.v -e --sv-engine=fast path_zero1
run d nvc --work=wd -r path_zero1
run o nvc --work=wo -r path_zero1
run f nvc --work=wf -r path_zero1

cat >gold.txt <<'EOF2'
100.000 y=1
207.000 y=0
300.000 y=1
308.000 y=0
400.000 y=1
610.000 q=5
700.000 q=0
810.000 q=a
900.000 q=0
901.000 q=3
962.000 q=7
EOF2

diff -u gold.txt o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
