set -xe

# An INTERCONNECT delay belongs to the module of its load and is rounded to
# the time precision of that module: 7 ps and
# 13 ps become 10 ps in a module with `timescale 1ns/10ps.

cat >netprec1.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0") (DESIGN "netprec1") (DIVIDER .) (TIMESCALE 1ps)
 (CELL (CELLTYPE "netprec1") (INSTANCE)
  (DELAY (ABSOLUTE (INTERCONNECT src.y dst.a (7) (13)))))
)
EOF2

cat >netprec1.v <<'EOF2'
`timescale 1ns/1ps
module drv(input a, output y);
  assign y = a;
endmodule

`timescale 1ns/10ps
module load(input a, output y);
  assign y = a;
endmodule

`timescale 1ns/1ps
module netprec1;
  reg a = 0;
  wire m, y;
  drv src (.a(a), .y(m));
  load dst (.a(m), .y(y));
  initial begin
    $sdf_annotate("netprec1.sdf", netprec1);
    #1 a = 1;
    #1 a = 0;
    #1;
  end
  always @(y) $display("y=%b at %0d", y, $realtime * 1000);
endmodule
EOF2

nvc --work=w -a netprec1.v -e netprec1 -r >out.txt
cat out.txt
grep -F 'y=1 at 1010' out.txt
grep -F 'y=0 at 2010' out.txt
