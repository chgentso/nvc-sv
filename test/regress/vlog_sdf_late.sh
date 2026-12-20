set -xe

# Verify delayed $sdf_annotate calls (after a delay or event control in an
# initial block) take effect when executed rather than at elaboration, retain
# unspecified transitions on partial updates, work across separate -e/-r, and
# produce identical results across all four SV engine modes.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >design.sv <<'EOF2'
`timescale 1ps/1ps

module dup_cell (input a, e, output z);
  buf (z, a);
  specify
    if (e == 1'b1) (a => z) = (1, 1);
    if (e == 1'b1) (a => z) = (2, 2);
  endspecify
endmodule

module edge_cell (input a, e, output z);
  buf (z, a);
  specify
    if (e == 1'b1) (posedge a => (z : a)) = (1, 1);
    if (e == 1'b1) (negedge a => (z : a)) = (1, 1);
  endspecify
endmodule

module top;
  reg a = 0, e = 0;
  wire zd, ze;
  integer cd = 0, ce = 0;

  dup_cell  ud (a, e, zd);
  edge_cell ue (a, e, ze);

  always @(zd) if ($time > 50) begin
    cd = cd + 1;
    case (cd)
      1: if (zd !== 1'b1 || $time != 111) $fatal(1, "FAIL zd rise1 %0t", $time);
      2: if (zd !== 1'b0 || $time != 207) $fatal(1, "FAIL zd fall1 %0t", $time);
      3: if (zd !== 1'b1 || $time != 313) $fatal(1, "FAIL zd rise2 %0t", $time);
      4: if (zd !== 1'b0 || $time != 407) $fatal(1, "FAIL zd fall2 %0t", $time);
      default: $fatal(1, "FAIL zd extra %0t", $time);
    endcase
  end

  always @(ze) if ($time > 50) begin
    ce = ce + 1;
    case (ce)
      1: if (ze !== 1'b1 || $time != 103) $fatal(1, "FAIL ze rise1 %0t", $time);
      2: if (ze !== 1'b0 || $time != 205) $fatal(1, "FAIL ze fall1 %0t", $time);
      3: if (ze !== 1'b1 || $time != 303) $fatal(1, "FAIL ze rise2 %0t", $time);
      4: if (ze !== 1'b0 || $time != 405) $fatal(1, "FAIL ze fall2 %0t", $time);
      default: $fatal(1, "FAIL ze extra %0t", $time);
    endcase
  end

  initial begin
    $sdf_annotate("early.sdf", top);
    #10 e = 1;
    #90 a = 1;
    #100 a = 0;
    #50 $sdf_annotate("late.sdf", top);
    #50 a = 1;
    #100 a = 0;
    #50;
    if (cd != 4 || ce != 4)
      $fatal(1, "FAIL counts cd=%0d ce=%0d", cd, ce);
    $display("PASS");
    $finish(0);
  end
endmodule
EOF2

cat >early.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "dup_cell") (INSTANCE ud)
    (DELAY (ABSOLUTE
      (COND e == 1'b1 (IOPATH a z (3) (5)))
      (COND e == 1'b1 (IOPATH a z () (7)))
      (COND e == 1'b1 (IOPATH a z (11) ()))
    )))
  (CELL (CELLTYPE "edge_cell") (INSTANCE ue)
    (DELAY (ABSOLUTE
      (COND e == 1'b1 (IOPATH (posedge a) z (3) (41)))
      (COND e == 1'b1 (IOPATH (negedge a) z (43) (5)))
    )))
)
EOF2

cat >late.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "dup_cell") (INSTANCE ud)
    (DELAY (ABSOLUTE (COND e == 1'b1 (IOPATH a z (13) ())))))
)
EOF2

nvc -a design.sv

nvc -e top 2>elab.err
grep -q 'annotated 6 of 6 records, 0 warnings' elab.err
nvc -r top | grep -qx 'PASS'

nvc --rtl-islands=off -e top
nvc --rtl-islands=off -r top | grep -qx 'PASS'

nvc --sv-engine=fast -e top
nvc --sv-engine=fast -r top | grep -qx 'PASS'

nvc --sv-engine=core -e top
nvc --sv-engine=core -r top | grep -qx 'PASS'
