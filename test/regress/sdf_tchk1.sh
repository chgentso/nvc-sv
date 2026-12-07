set -xe

# SDF timing check entries annotate the timing checks of a specify block
# (IEEE 1800-2017 Table 32-2): SETUP and HOLD reach $setup, $hold and the
# limits of $setuphold, SETUPHOLD reaches all three, RECOVERY, REMOVAL and
# RECREM likewise, SKEW reaches $skew, WIDTH $width and PERIOD $period.  A
# negative limit is kept for $setuphold and $recrem and set to 0 with a
# warning for the others.  BIDIRECTSKEW and NOCHANGE name checks that are
# not modelled and are warned about.

cat >tchk1.v <<'EOF2'
module tcell (output q, input [1:0] d, input clk, rst);
  reg r;
  assign q = r;
  always @(posedge clk) r <= d[0];
  specify
    $setup(d, posedge clk, 1);                  // 0
    $hold(posedge clk, d, 1);                   // 1
    $setuphold(posedge clk, d, 1, 1);           // 2
    $recovery(posedge rst, posedge clk, 1);     // 3
    $removal(posedge rst, posedge clk, 1);      // 4
    $recrem(posedge rst, posedge clk, 1, 1);    // 5
    $skew(posedge clk, posedge rst, 1);         // 6
    $width(posedge clk, 1);                     // 7
    $period(posedge clk, 2);                    // 8
    $width(negedge clk, 1);                     // 9
    $setuphold(negedge clk, d[0], 1, 1);        // 10
  endspecify
endmodule

module tchk1;
  reg [1:0] d = 0;
  reg clk = 0, rst = 0;
  wire q;
  tcell u1 (.q(q), .d(d), .clk(clk), .rst(rst));
endmodule
EOF2

cat >tchk1.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (TIMESCALE 1ns)
 (CELL (CELLTYPE "tcell")
  (INSTANCE u1)
  (TIMINGCHECK
   (SETUP d (posedge clk) (3))
   (HOLD d (posedge clk) (4))
   (SETUP d (negedge clk) (5))
   (SETUPHOLD d (posedge clk) (-6) (7))
   (RECOVERY (posedge clk) (posedge rst) (8))
   (REMOVAL (posedge clk) (posedge rst) (9))
   (RECREM (posedge clk) (posedge rst) (10) (-11))
   (SKEW (posedge rst) (posedge clk) (12))
   (WIDTH (posedge clk) (13))
   (WIDTH clk (14))
   (PERIOD (posedge clk) (15))
   (SETUPHOLD d[0] (negedge clk) (16) (17))
   (NOCHANGE d (posedge clk) (1) (2))
   (BIDIRECTSKEW rst clk (1) (2))
  )
 )
)
EOF2

# Indices are those of the checks in the source.  SETUP and HOLD annotate
# $setup, $hold and one limit of the $setuphold of the same events, SETUPHOLD
# all three, a name without an edge matches every edge, and the SDF names
# the data event first.  Negative limits: kept for $setuphold and $recrem
# (T 2 and T 5), 0 for the others.
cat >gold.txt <<'EOF2'
I W.tchk1.u1
T 0 A 3000000
T 2 A 3000000 -
T 1 A 4000000
T 2 A - 4000000
T 10 A 5000000 -
T 0 A 0
T 1 A 7000000
T 2 A -6000000 7000000
T 3 A 8000000
T 5 A 8000000 -
T 4 A 9000000
T 5 A - 9000000
T 3 A 10000000
T 4 A 0
T 5 A 10000000 -11000000
T 6 A 12000000
T 7 A 13000000
T 7 A 14000000
T 9 A 14000000
T 8 A 15000000
T 10 A 16000000 17000000
EOF2

cat >gold.log <<'EOF2'
warning: negative delay in instance W.tchk1.u1 is set to zero
warning: negative delay in instance W.tchk1.u1 is set to zero
warning: timing check annotation of NOCHANGE in instance W.tchk1.u1 is not supported: the limits are ignored
warning: timing check annotation of BIDIRECTSKEW in instance W.tchk1.u1 is not supported: the limits are ignored
SDF: annotated 12 of 14 records, 4 warnings
  negative value: 2
  unsupported construct: 2
EOF2

nvc --work=w -a tchk1.v
nvc --work=w -e --sdf=tchk1.sdf --sdf-log=tchk1.log --dump-sdf-records tchk1 \
    >out.txt 2>err.txt
diff -u gold.txt out.txt
diff -u gold.log tchk1.log
grep -F 'annotated 12 of 14 records, 4 warnings' err.txt
