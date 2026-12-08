set -xe

# Every kind of SDF entry on cells with specify paths and timing checks:
# IOPATH with COND, CONDELSE and edges, bit selects, INCREMENT, PATHPULSE
# and PATHPULSEPERCENT, DEVICE, PORT, INTERCONNECT, timing checks, a
# wildcard cell, and the diagnostics for what does not match.

cat >annot2.v <<'EOF2'
module sdflut (output y, input a, d, en, rst);
  assign y = a & d;
  specify
    (a => y) = (1, 2);
    if (en == 1'b1 && !rst) (d => y) = 3;
    ifnone (d => y) = 4;
    (rst *> y) = 5;
  endspecify
endmodule

module sdfreg (output q, input clk, d);
  reg r;
  assign q = r;
  always @(posedge clk) r <= d;
  specify
    (posedge clk => (q +: d)) = (6, 7);
    $setup(d, posedge clk, 1);
    $hold(posedge clk, d, 1);
    $setuphold(posedge clk, d, 1, 1);
    $width(posedge clk, 2);
  endspecify
endmodule

module sdfbus (output [3:0] o, input [3:0] i);
  assign o = i;
  specify
    (i[2] => o[2]) = 1;
    (i[3] => o[3]) = 1;
  endspecify
endmodule

module annot2;
  reg a = 0, d = 0, en = 0, rst = 0, clk = 0;
  wire y1, y3, q;
  wire [3:0] o;
  sdflut u1 (.y(y1), .a(a), .d(d), .en(en), .rst(rst));
  sdflut u3 (.y(y3), .a(a), .d(y1), .en(en), .rst(rst));
  sdfreg u2 (.q(q), .clk(clk), .d(y1));
  sdfbus b (.o(o), .i({4{a}}));
endmodule
EOF2

cat >annot2.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (DIVIDER /)
 (TIMESCALE 1ns)
 (CELL (CELLTYPE "sdflut")
  (INSTANCE u1)
  (DELAY
   (ABSOLUTE
    (IOPATH a y (1.5:2:2.5) (3))
    (COND (en == 1'b1) && !rst (IOPATH d y (4:5:6)))
    (COND en (IOPATH d y (99)))
    (CONDELSE (IOPATH d y (7)))
    (IOPATH rst y (8))
    (IOPATH nosuch y (9))
    (IOPATH a y (-3) (2))
    (DEVICE y (10))
    (PORT d (11) (12))
   )
   (INCREMENT (IOPATH a y (1) (-5)))
   (PATHPULSE a y (1) (2))
   (PATHPULSEPERCENT (50))
  )
 )
 (CELL (CELLTYPE "sdflut")
  (INSTANCE *)
  (DELAY (ABSOLUTE (IOPATH rst y (20:30:40))))
 )
 (CELL (CELLTYPE "sdfreg")
  (INSTANCE u2)
  (DELAY (ABSOLUTE (IOPATH (posedge clk) q (1) (2))))
  (TIMINGCHECK
   (SETUP d (posedge clk) (3))
   (HOLD d (posedge clk) (4))
   (SETUP d (negedge clk) (5))
   (SETUPHOLD d (posedge clk) (6) (7))
   (WIDTH (posedge clk) (8))
  )
 )
 (CELL (CELLTYPE "sdfreg")
  (INSTANCE u1)
  (DELAY (ABSOLUTE (IOPATH (posedge clk) q (1) (2))))
 )
 (CELL (CELLTYPE "sdflut")
  (INSTANCE nope)
  (DELAY (ABSOLUTE (IOPATH a y (1))))
 )
 (CELL (CELLTYPE "sdfbus")
  (INSTANCE b)
  (DELAY (ABSOLUTE (IOPATH i[2] o[2] (5)) (IOPATH i o (6)) (IOPATH i[1] o[1] (7))))
 )
 (CELL (CELLTYPE "annot2")
  (INSTANCE)
  (DELAY (ABSOLUTE
   (INTERCONNECT u1/y u2/d (1:2:3) (4))
   (INTERCONNECT u1/y u1/a (0))
   (INTERCONNECT u1/y u1/y (0))
  ))
 )
)
EOF2

cat >gold.txt <<'EOF2'
I W.annot2.u1
P 0 - - A 2000000 3000000 2000000 2000000 3000000 3000000 2000000 2000000 3000000 3000000 3000000 2000000
P 1 - - A 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000
P 2 - - A 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000 7000000
P 3 - - A 8000000 8000000 8000000 8000000 8000000 8000000 8000000 8000000 8000000 8000000 8000000 8000000
P 0 - - A 0 2000000 0 0 2000000 2000000 0 0 2000000 2000000 2000000 0
D 0 A 10000000 10000000 10000000 10000000 10000000 10000000 10000000 10000000 10000000 10000000 10000000 10000000
N 2 - - - - A 11000000 12000000 11000000 11000000 12000000 12000000 11000000 11000000 12000000 12000000 12000000 11000000
P 0 - - I 1000000 -5000000 1000000 1000000 -5000000 -5000000 1000000 1000000 -5000000 -5000000 1000000 -5000000
U 0 A 1000000 2000000
U 0 % 50 50
U 1 % 50 50
U 2 % 50 50
U 3 % 50 50
P 3 - - A 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000
N 1 - W.annot2.u1 y - A 0 0 0 0 0 0 0 0 0 0 0 0
I W.annot2.u3
P 3 - - A 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000 30000000
I W.annot2.u2
P 0 - - A 1000000 2000000 1000000 1000000 2000000 2000000 1000000 1000000 2000000 2000000 2000000 1000000
T 0 A 3000000
T 2 A 3000000 -
T 1 A 4000000
T 2 A - 4000000
T 0 A 6000000
T 1 A 7000000
T 2 A 6000000 7000000
T 3 A 8000000
N 2 - W.annot2.u1 y - A 2000000 4000000 2000000 2000000 4000000 4000000 2000000 2000000 4000000 4000000 4000000 2000000
I W.annot2.b
P 0 2 2 A 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000
P 0 - - A 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000
P 1 - - A 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000 6000000
EOF2

cat >gold.log <<'EOF2'
warning: no path from d to y in instance W.annot2.u1 has the edge or condition of the SDF entry
warning: no module path from nosuch to y in instance W.annot2.u1
warning: negative delay in instance W.annot2.u1 is set to zero
warning: cell type sdfreg of the SDF entry for instance W.annot2.u1 does not match module sdflut: the entry is ignored
warning: INTERCONNECT to u1.y: no input port y in instance W.annot2.u1
warning: no timing check in instance W.annot2.u2 matches the SDF check on d and clk
warning: no module path from i[1] to o[1] in instance W.annot2.b
warning: instance annot2.nope in the SDF file is not in the design
warning: INTERCONNECT u1.y u1.a matched but no delay could be applied to the load
SDF: annotated 19 of 27 records, 1 matched but not applied, 9 warnings
  instance not found: 1
  cell type mismatch: 1
  no matching path: 2
  no matching timing check: 1
  no matching port: 1
  condition mismatch: 1
  negative value: 1
  matched but not applied: 1
EOF2

nvc --work=w -a annot2.v
nvc --work=w -e --sdf=annot2.sdf --sdf-log=annot2.log --dump-sdf-records annot2 \
    >out.txt 2>err.txt
diff -u gold.txt out.txt
diff -u gold.log annot2.log
grep -F 'annotated 19 of 27 records, 1 matched but not applied, 9 warnings' err.txt
grep -F 'no module path from nosuch to y' err.txt

# With --sdf-strict the mismatches are errors
! nvc --work=w -e --sdf=annot2.sdf --sdf-strict annot2 2>err2.txt
grep -F 'Error: (init): SDF: no module path from nosuch to y' err2.txt
