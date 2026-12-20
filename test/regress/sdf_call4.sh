set -xe

# Delayed $sdf_annotate calls after a delay or event control are applied when
# executed rather than at elaboration, with no unsupported-call warning.

cat >early.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0") (DESIGN "call4") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "bcell") (INSTANCE u)
  (DELAY (ABSOLUTE (IOPATH a y (7) (7)))))
)
EOF2

cat >late.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0") (DESIGN "call4") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "bcell") (INSTANCE u)
  (DELAY (ABSOLUTE (IOPATH a y (11) (11)))))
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
  integer n = 0;
  bcell u (.y(y), .a(a));
  always @(y) if ($time > 10) begin
    n = n + 1;
    case (n)
      1: if (y !== 1'b1 || $time != 17) $fatal(1, "FAIL early rise %0t", $time);
      2: if (y !== 1'b0 || $time != 71) $fatal(1, "FAIL late fall %0t", $time);
      default: $fatal(1, "FAIL extra %0t", $time);
    endcase
  end
  initial begin
    $sdf_annotate("early.sdf", call4);
    #10 a = 1;
    #40 $sdf_annotate("late.sdf", call4);
    #10 a = 0;
    #30;
    if (n != 2) $fatal(1, "FAIL count %0d", n);
    $display("PASS");
    $finish(0);
  end
endmodule
EOF2

nvc --work=w -a call4.v -e call4 2>err.txt
cat err.txt
! grep -F 'after a delay or event control' err.txt
grep -q 'annotated 2 of 2 records, 0 warnings' err.txt
nvc --work=w -r call4 | grep -qx 'PASS'
