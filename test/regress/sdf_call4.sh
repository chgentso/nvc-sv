set -xe

# A $sdf_annotate call after a delay or event control is annotated at
# elaboration, not when it executes: say so instead of silently using the
# wrong delays.  A call at time zero is silent.

cat >call4.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0") (DESIGN "call4") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "bcell") (INSTANCE u)
  (DELAY (ABSOLUTE (IOPATH a y (7) (7)))))
)
EOF2

cat >call4.v <<'EOF2'
`timescale 1ps/1ps
module bcell (output y, input a);
  buf (y, a);
  specify
    (a => y) = 1;
  endspecify
endmodule

module call4;
  reg a = 0;
  wire y;
  bcell u (.y(y), .a(a));
  initial begin
    $sdf_annotate("call4.sdf", call4);
    #50 $sdf_annotate("call4.sdf", call4);
    $sdf_annotate("call4.sdf", call4);
  end
endmodule
EOF2

nvc --work=w -a call4.v -e call4 2>err.txt
cat err.txt
grep -F '2 $sdf_annotate calls' err.txt
grep -F 'after a delay or event control' err.txt
