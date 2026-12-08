set -xe

# The scope of --sdf=SCOPE=FILE is a path from the top level, with or without
# the library, or relative to the top-level instance.  A scope that is not in
# the design is one error, and a file that annotates nothing is reported once.

cat >scope1.v <<'EOF2'
module xcell (output y, input a);
  assign y = a;
  specify (a => y) = 1; endspecify
endmodule

module dutm (output y, input a);
  xcell u1 (.y(y), .a(a));
endmodule

module scope1;
  reg a = 0;
  wire y;
  dutm dut (.y(y), .a(a));
endmodule
EOF2

cat >scope.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (CELL (CELLTYPE "dutm") (INSTANCE)
  (DELAY (ABSOLUTE (IOPATH a y (1) (2)))))
 (CELL (CELLTYPE "xcell") (INSTANCE u1)
  (DELAY (ABSOLUTE (IOPATH a y (1) (2))))))
EOF2

cat >cell.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (CELL (CELLTYPE "xcell") (INSTANCE u1)
  (DELAY (ABSOLUTE (IOPATH a y (1) (2))))))
EOF2

nvc --work=w -a scope1.v

# Absolute, with and without the library, and relative
for s in scope1.dut w.scope1.dut dut; do
  nvc --work=w -e --sdf=$s=cell.sdf --sdf-strict scope1 2>err.txt
  grep -F 'annotated 1 of 1 records, 0 warnings' err.txt
done

# A scope that is not in the design: one error naming it
! nvc --work=w -e --sdf=nosuch=scope.sdf scope1 2>err.txt
grep -F 'SDF scope nosuch (scope1.nosuch) is not an instance of the design' \
     err.txt
test $(grep -c 'in the SDF file is not in the design' err.txt) = 0
test $(grep -c 'SDF scope' err.txt) = 1

# The scope exists but nothing matches below it: a warning, an error when
# strict
cat >none.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (CELL (CELLTYPE "xcell") (INSTANCE zz)
  (DELAY (ABSOLUTE (IOPATH a y (1) (2))))))
EOF2

nvc --work=w -e --sdf=dut=none.sdf scope1 2>err.txt
grep -F 'SDF file none.sdf annotated none of its 1 records' err.txt

! nvc --work=w -e --sdf=dut=none.sdf --sdf-strict scope1 2>err.txt
grep -F 'SDF file none.sdf annotated none of its 1 records' err.txt
