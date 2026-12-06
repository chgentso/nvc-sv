set -xe

# Module path delays of a leaf cell (IEEE 1800-2017 30.4 to 30.6): rise and
# fall delays, the transitions to and from z and x of a list of twelve
# values, pulses shorter than the delay, and a path delay against a
# distributed delay (the larger is used).  The kernel, the islands and the
# fast engine give the same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path1.v <<'EOF2'
`timescale 1ns/1ps

module p_buf (output y, input a);
  assign y = a;
  specify
    (a => y) = (2, 3);
  endspecify
endmodule

module p_tri (output y, input a, en);
  assign y = en ? a : 1'bz;
  specify
    (a, en *> y) = (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
  endspecify
endmodule

// A path longer than the distributed delay replaces it, a shorter path
// does not
module p_long (output y, input a);
  assign #1 y = a;
  specify
    (a => y) = 4;
  endspecify
endmodule

module p_short (output y, input a);
  assign #5 y = a;
  specify
    (a => y) = 2;
  endspecify
endmodule

module path1;
  reg a = 0, en = 0;
  wire yb, yt, yl, ys;
  p_buf  ub (.y(yb), .a(a));
  p_tri  ut (.y(yt), .a(a), .en(en));
  p_long  ul (.y(yl), .a(a));
  p_short us (.y(ys), .a(a));

  always @(yb) $display("%0.3f buf=%b", $realtime, yb);
  always @(yt) $display("%0.3f tri=%b", $realtime, yt);
  always @(yl) $display("%0.3f long=%b", $realtime, yl);
  always @(ys) $display("%0.3f short=%b", $realtime, ys);

  initial begin
    #100 a = 1;         // buf rise 2, long 4, short 5
    #100 a = 0;         // buf fall 3
    #100 a = 1;
    #1 a = 0;           // a pulse shorter than the buf rise delay: rejected
    #100 a = 1'bx;
    #100 a = 0;
    #100 en = 1;        // z -> 0: tz0 = 6
    #100 a = 1;         // 0 -> 1: t01 = 1
    #100 a = 0;         // 1 -> 0: t10 = 2
    #100 a = 1;
    #100 en = 0;        // 1 -> z: t1z = 5
    #100 en = 1;        // z -> 1: tz1 = 4
    #100 a = 1'bx;      // 1 -> x: t1x = 9
    #100 a = 0;         // x -> 0: tx0 = 10
    #100 a = 1'bx;      // 0 -> x: t0x = 7
    #100 a = 1;         // x -> 1: tx1 = 8
    #100 a = 0;
    #100 en = 0;        // 0 -> z: t0z = 3
    #100 a = 1'bx;
    #100 en = 1;        // z -> x: tzx = 12
    #100 en = 0;        // x -> z: txz = 11
    #100 $finish;
  end
endmodule
EOF2

cat >gold.txt <<'EOF2'
3.000 buf=0
4.000 long=0
5.000 short=0
102.000 buf=1
104.000 long=1
105.000 short=1
203.000 buf=0
204.000 long=0
205.000 short=0
403.000 buf=x
405.000 long=x
406.000 short=x
504.000 buf=0
505.000 long=0
506.000 short=0
607.000 tri=0
702.000 tri=1
703.000 buf=1
705.000 long=1
706.000 short=1
803.000 tri=0
804.000 buf=0
805.000 long=0
806.000 short=0
902.000 tri=1
903.000 buf=1
905.000 long=1
906.000 short=1
1006.000 tri=z
1105.000 tri=1
1204.000 buf=x
1205.000 long=x
1206.000 short=x
1210.000 tri=x
1304.000 buf=0
1305.000 long=0
1306.000 short=0
1311.000 tri=0
1403.000 buf=x
1405.000 long=x
1406.000 short=x
1408.000 tri=x
1503.000 buf=1
1505.000 long=1
1506.000 short=1
1509.000 tri=1
1603.000 tri=0
1604.000 buf=0
1605.000 long=0
1606.000 short=0
1704.000 tri=z
1803.000 buf=x
1805.000 long=x
1806.000 short=x
1913.000 tri=x
2012.000 tri=z
EOF2

# Remove the engine-specific parts of a log so that runs compare per time step
run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wd -a path1.v -e path1
nvc --work=wo -a path1.v -e --rtl-islands=off path1
nvc --work=wf -a path1.v -e --sv-engine=fast path1
run d nvc --work=wd -r path1
run o nvc --work=wo -r path1
run f nvc --work=wf -r path1
diff -u gold.txt o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
