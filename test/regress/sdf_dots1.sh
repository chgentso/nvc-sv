set -xe

# With DIVIDER "/" a dot belongs to the name, so "u.0.0_x" is one instance
# name and not "u", a dot and the real number "0.0_".  Numbers in delay
# values and a "." divider with escaped dots keep working.

cat >dots1.v <<'EOF2'
`timescale 1ns/1ps
module ccell (input a, output y);
  assign y = a;
  specify (a => y) = (1, 1); endspecify
endmodule

module dots1;
  reg a = 0;
  wire y1, y2, y3;
  ccell \u.0.0_x (.a(a), .y(y1));
  ccell \m.1 (.a(a), .y(y2));
  ccell plain (.a(a), .y(y3));
endmodule
EOF2

cat >slash.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "dots1") (DIVIDER /) (TIMESCALE 1ns)
 (CELL (CELLTYPE "ccell") (INSTANCE u.0.0_x)
  (DELAY (ABSOLUTE (IOPATH a y (2.5) (3.0e0)))))
 (CELL (CELLTYPE "ccell") (INSTANCE m.1)
  (DELAY (ABSOLUTE (IOPATH a y (0.5:1.0:1.5) (2)))))
 (CELL (CELLTYPE "ccell") (INSTANCE plain)
  (DELAY (ABSOLUTE (IOPATH a y (1.0) (1.0))))))
EOF2

cat >esc.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "dots1") (DIVIDER .) (TIMESCALE 1ns)
 (CELL (CELLTYPE "ccell") (INSTANCE u\.0\.0_x)
  (DELAY (ABSOLUTE (IOPATH a y (2.5) (3.0e0)))))
 (CELL (CELLTYPE "ccell") (INSTANCE m\.1)
  (DELAY (ABSOLUTE (IOPATH a y (0.5:1.0:1.5) (2)))))
 (CELL (CELLTYPE "ccell") (INSTANCE plain)
  (DELAY (ABSOLUTE (IOPATH a y (1.0) (1.0))))))
EOF2

nvc --work=w -a dots1.v

nvc --work=w -e --sdf=slash.sdf --sdf-strict dots1 2>err.txt
grep -F 'annotated 3 of 3 records, 0 warnings' err.txt

nvc --work=w -e --sdf=esc.sdf --sdf-strict dots1 2>err.txt
grep -F 'annotated 3 of 3 records, 0 warnings' err.txt
