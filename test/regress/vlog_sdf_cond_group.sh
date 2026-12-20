set -xe

# Verify SDF COND matching preserves explicit binary parenthesis grouping,
# applies Verilog operator precedence when unparenthesized, and keeps escaped
# identifier names distinct from comparison expressions.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >design.sv <<'EOF2'
`timescale 1ps/1ps

module cg_cell (input a, e, f, g, h, output zl, zr, zo, ze);
  wire \e==1'b1 = h;
  buf (zl, a), (zr, a), (zo, a), (ze, a);
  specify
    if (((e == 1'b1) && (f == 1'b0)) && (g == 1'b1)) (a => zl) = (1, 1);
    if ((e == 1'b1) && ((f == 1'b0) && (g == 1'b1))) (a => zr) = (1, 1);
    if ((e == 1'b1) || ((f == 1'b1) && (g == 1'b1))) (a => zo) = (1, 1);
    if (\e==1'b1 ) (a => ze) = (1, 1);
  endspecify
endmodule

module top;
  reg a = 0, e = 0, f = 1, g = 0, h = 0;
  wire zl, zr, zo, ze;
  integer t_zl = 0, t_zr = 0, t_zo = 0, t_ze = 0;

  cg_cell u (a, e, f, g, h, zl, zr, zo, ze);

  always @(zl) if ($time > 50 && zl === 1'b1) t_zl = $time;
  always @(zr) if ($time > 50 && zr === 1'b1) t_zr = $time;
  always @(zo) if ($time > 50 && zo === 1'b1) t_zo = $time;
  always @(ze) if ($time > 50 && ze === 1'b1) t_ze = $time;

  initial begin
    #10 e = 1; f = 0; g = 1; h = 1;
    #90 a = 1;
    #100;
    if (t_zl != 103 || t_zr != 107 || t_zo != 111 || t_ze != 115)
      $fatal(1, "FAIL zl=%0d zr=%0d zo=%0d ze=%0d", t_zl, t_zr, t_zo, t_ze);
    $display("PASS");
    $finish(0);
  end
endmodule
EOF2

cat >cg.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "cg_cell") (INSTANCE u)
    (DELAY (ABSOLUTE
      (COND ((e == 1'b1 && f == 1'b0) && g == 1'b1) (IOPATH a zl (3) (5)))
      (COND (e == 1'b1 && (f == 1'b0 && g == 1'b1)) (IOPATH a zr (7) (9)))
      (COND e == 1'b1 || f == 1'b1 && g == 1'b1 (IOPATH a zo (11) (13)))
      (COND e\=\=1\'b1 (IOPATH a ze (15) (17)))
      (COND (e == 1'b1 && (f == 1'b0 && g == 1'b1)) (IOPATH a zl (91) (93)))
      (COND ((f == 1'b0 && e == 1'b1) && g == 1'b1) (IOPATH a zl (91) (93)))
      (COND e == 1'b1 (IOPATH a ze (91) (93)))
    )))
)
EOF2

nvc -a design.sv

nvc -e --sdf=cg.sdf top 2>elab.err
grep -q 'annotated 4 of 7 records, 3 warnings' elab.err
nvc -r top | grep -qx 'PASS'

nvc --rtl-islands=off -e --sdf=cg.sdf top
nvc --rtl-islands=off -r top | grep -qx 'PASS'

nvc --sv-engine=fast -e --sdf=cg.sdf top
nvc --sv-engine=fast -r top | grep -qx 'PASS'

nvc --sv-engine=core -e --sdf=cg.sdf top
nvc --sv-engine=core -r top | grep -qx 'PASS'
