set -xe

# SDF annotation of instances: generate blocks, an array of instances, a
# nested instance with a path and a wildcard cell.  The records are dumped
# in file order for each instance (delays are femtoseconds).

cat >annot1.v <<'EOF2'
module rcell (output y, input a);
  assign y = a;
  specify (a => y) = 1; endspecify
endmodule
module mid (output y, input a);
  rcell c (.y(y), .a(a));
endmodule
module top;
  reg a = 0; wire [3:0] y;
  genvar i;
  generate for (i = 0; i < 2; i = i + 1) begin : g
    rcell u (.y(y[i]), .a(a));
  end endgenerate
  rcell arr [3:2] (.y(y[3:2]), .a({a, a}));
  mid m (.y(y[0]), .a(a));
endmodule
EOF2

cat >annot1.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DIVIDER /) (TIMESCALE 1ns)
 (CELL (CELLTYPE "rcell") (INSTANCE g\[0\]/u) (DELAY (ABSOLUTE (IOPATH a y (1)))))
 (CELL (CELLTYPE "rcell") (INSTANCE g\[1\]/u) (DELAY (ABSOLUTE (IOPATH a y (2)))))
 (CELL (CELLTYPE "rcell") (INSTANCE arr\[2\]) (DELAY (ABSOLUTE (IOPATH a y (3)))))
 (CELL (CELLTYPE "rcell") (INSTANCE arr\[3\]) (DELAY (ABSOLUTE (IOPATH a y (4)))))
 (CELL (CELLTYPE "rcell") (INSTANCE m/c) (DELAY (ABSOLUTE (IOPATH a y (5)))))
 (CELL (CELLTYPE "rcell") (INSTANCE *) (DELAY (ABSOLUTE (IOPATH a y (9)))))
)
EOF2

cat >gold.txt <<'EOF2'
I W.top.g[0].u
P 0 - - A 1000000 1000000 1000000 1000000 1000000 1000000 1000000 1000000 1000000 1000000 1000000 1000000
P 0 - - A 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000
I W.top.g[1].u
P 0 - - A 2000000 2000000 2000000 2000000 2000000 2000000 2000000 2000000 2000000 2000000 2000000 2000000
P 0 - - A 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000
I W.top.arr[3]
P 0 - - A 4000000 4000000 4000000 4000000 4000000 4000000 4000000 4000000 4000000 4000000 4000000 4000000
P 0 - - A 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000
I W.top.arr[2]
P 0 - - A 3000000 3000000 3000000 3000000 3000000 3000000 3000000 3000000 3000000 3000000 3000000 3000000
P 0 - - A 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000
I W.top.m.c
P 0 - - A 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000 5000000
P 0 - - A 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000 9000000
EOF2

nvc --work=w -a annot1.v
nvc --work=w -e --sdf=annot1.sdf --dump-sdf-records top >out.txt 2>err.txt
diff -u gold.txt out.txt
grep -F 'annotated 6 of 6 records, 0 warnings' err.txt
