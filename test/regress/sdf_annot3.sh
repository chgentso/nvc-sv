set -xe

# $sdf_annotate calls are collected when the design is elaborated: a scope
# argument, a default scope, the min:typ:max choice and scale factors, and
# the calls that are ignored with a warning (not constant, not in an initial
# block, missing file).  --no-sdf ignores all of them.

cat >annot3.v <<'EOF2'
module rcell (output y, input a);
  assign y = a;
  specify (a => y) = 1; endspecify
endmodule

module sub (output y, input a);
  rcell c (.y(y), .a(a));
  // Not in an initial block
  always @(a) $sdf_annotate("sub.sdf");
endmodule

module annot3;
  reg a = 0;
  reg [39:0] name = "x.sdf";
  wire y1, y2, y3;
  rcell u1 (.y(y1), .a(a));
  rcell u2 (.y(y2), .a(a));
  sub s (.y(y3), .a(a));
  initial begin
    // The scope is an instance, the corner and the scale factors follow
    $sdf_annotate("annot3.sdf", u1, , , "MAXIMUM", "1.0:1.0:2.0");
    // The default scope is the instance of the call
    $sdf_annotate("annot3b.sdf", , , , "MINIMUM");
    // Not a constant
    $sdf_annotate(name);
    // A file that does not exist
    $sdf_annotate("missing.sdf");
  end
endmodule
EOF2

cat >annot3.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DIVIDER /) (TIMESCALE 1ns)
 (CELL (CELLTYPE "rcell") (INSTANCE *)
  (DELAY (ABSOLUTE (IOPATH a y (1:2:3) (4:5:6))))))
EOF2

cat >annot3b.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DIVIDER /) (TIMESCALE 1ns)
 (CELL (CELLTYPE "rcell") (INSTANCE u2)
  (DELAY (ABSOLUTE (IOPATH a y (7:8:9))))))
EOF2

cat >gold.txt <<'EOF2'
I W.annot3.u1
P 0 - - A 6000000 12000000 6000000 6000000 12000000 12000000 6000000 6000000 12000000 12000000 12000000 6000000
I W.annot3.u2
P 0 - - A 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000
EOF2

nvc --work=w -a annot3.v
nvc --work=w -e --dump-sdf-records annot3 >out.txt 2>err.txt
diff -u gold.txt out.txt
grep -F 'the file name of $sdf_annotate in instance W.annot3 is not a constant' err.txt
grep -F 'cannot read SDF file missing.sdf' err.txt
grep -F '1 $sdf_annotate call in instance W.annot3.s outside an initial block' err.txt

# The task does nothing at run time
nvc --work=w -r annot3

nvc --work=w -e --no-sdf --dump-sdf-records annot3 >out2.txt 2>err2.txt
[ ! -s out2.txt ]
! grep -F 'SDF' err2.txt
