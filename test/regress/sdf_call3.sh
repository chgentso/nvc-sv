set -xe

# The module_instance argument of $sdf_annotate is a hierarchical name found
# by normal name lookup (IEEE 1800-2017 32.9, 23.8): the calling module or
# an enclosing one denotes that instance itself, not a child of it.

cat >call3.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0") (DESIGN "call3") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "bcell") (INSTANCE u)
  (DELAY (ABSOLUTE (IOPATH a y (7) (7)))))
)
EOF2

cat >call3.v <<'EOF2'
`timescale 1ps/1ps
module bcell (output y, input a);
  buf (y, a);
  specify
    (a => y) = 1;
  endspecify
endmodule

module sub;
  reg a = 0;
  wire y;
  bcell u (.y(y), .a(a));
  initial begin
    $sdf_annotate("call3.sdf", call3.s);
    #20 a = 1;
    #20 $display("sub y=%b", y);
  end
  always @(y) $display("sub y=%b at %0t", y, $time);
endmodule

module call3;
  reg a = 0;
  wire y;
  bcell u (.y(y), .a(a));
  sub s ();
  initial begin
    $sdf_annotate("call3.sdf", call3);
    #10 a = 1;
    #20;
  end
  always @(y) $display("top y=%b at %0t", y, $time);
endmodule
EOF2

nvc --work=w -a call3.v -e call3 -r >out.txt 2>err.txt
cat out.txt err.txt
grep -F 'top y=1 at 17' out.txt
grep -F 'sub y=1 at 27' out.txt
! grep -F 'not in the design' err.txt
