set -xe

# A file that stops before its last closing parentheses (some tools write
# them like that): the complete records are kept with a warning, an error
# with --sdf-strict.  Anything else missing is still an error.

cat >trunc1.v <<'EOF2'
`timescale 1ps/1ps
module inv (output o, input i);
  not (o, i);
  specify (i => o) = (10, 10); endspecify
endmodule

module trunc1;
  reg a = 0;
  wire y;
  inv u (.o(y), .i(a));
  initial begin
    #100 a = 1;
    #1000 $display("y=%b t=%0t", y, $time);
    #100 $finish;
  end
  always @(y) $display("%0t y=%b", $time, y);
endmodule
EOF2

# The last ABSOLUTE is closed, the DELAY, CELL and DELAYFILE are not
cat >tr.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "trunc1") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "inv") (INSTANCE u)
  (DELAY (ABSOLUTE
    (IOPATH i o (50:50:50) (70:70:70))
)
EOF2

nvc -a trunc1.v
nvc -e --sdf=tr.sdf --sdf-log=tr.log trunc1 -r 2>err.txt >out.txt
cat err.txt out.txt tr.log
grep -q "SDF: unexpected end of file: 3 closing parentheses assumed" err.txt
grep -q "annotated 1 of 1 records, 1 warning" tr.log
grep -qx '170 y=0' out.txt

! nvc -e --sdf=tr.sdf --sdf-strict trunc1 2>err.txt
cat err.txt
grep -q "Error: SDF: unexpected end of file: 3 closing parentheses assumed" err.txt

# One parenthesis short is one parenthesis assumed
head -n 5 tr.sdf >tr4.sdf
echo ")" >>tr4.sdf
nvc -e --sdf=tr4.sdf trunc1 2>err.txt
grep -q "unexpected end of file: 2 closing parentheses assumed" err.txt

# The end of the file in the middle of a value is an error
cat >bad.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "trunc1") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "inv") (INSTANCE u)
  (DELAY (ABSOLUTE
    (IOPATH i o (50:50:
EOF2
! nvc -e --sdf=bad.sdf trunc1 2>err.txt
cat err.txt
grep -q "unexpected end of file while parsing" err.txt
! grep -q "closing parenthes" err.txt
