set -xe

# Command line handling of --sdf: scope prefix, strict mode, log file,
# unreadable file and a syntax error

cat >cli1.v <<'EOF2'
module xcell (output y, input a);
  assign y = a;
  specify (a => y) = 1; endspecify
endmodule

module cli1;
  reg a = 0;
  wire y;
  xcell u1 (.y(y), .a(a));
endmodule
EOF2

cat >good.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (CELL (CELLTYPE "xcell") (INSTANCE u1)
  (DELAY (ABSOLUTE (IOPATH a y (1) (2))))))
EOF2

cat >scoped.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (CELL (CELLTYPE "xcell") (INSTANCE)
  (DELAY (ABSOLUTE (IOPATH a y (1) (2))))))
EOF2

printf '(DELAYFILE (SDFVERSION "3.0") (CELL (CELLTYPE "x"\n' >bad.sdf

nvc --work=w -a cli1.v

nvc --work=w -e --sdf=good.sdf cli1 2>err.txt
grep -F 'annotated 1 of 1 records, 0 warnings' err.txt

nvc --work=w -e --sdf=cli1=good.sdf --sdf-strict --sdf-log=cli1.log cli1
grep -F 'annotated 1 of 1 records, 0 warnings' cli1.log

nvc --work=w -e --sdf=cli1.u1=scoped.sdf --dump-sdf-records cli1 2>err.txt \
    | grep -F 'I W.cli1.u1'
grep -F 'annotated 1 of 1 records, 0 warnings' err.txt

# The instance is not in the design
! nvc --work=w -e --sdf=cli1.u1=good.sdf --sdf-strict cli1 2>err.txt
grep -F 'instance cli1.u1.u1 in the SDF file is not in the design' err.txt

nvc --work=w -e --no-sdf --sdf=good.sdf cli1

! nvc --work=w -e --sdf=missing.sdf cli1 2>err.txt
grep 'cannot read SDF file missing.sdf' err.txt

! nvc --work=w -e --sdf=bad.sdf cli1 2>err.txt
grep -i 'error' err.txt
