set -xe

cat > cell.sv <<'SVEOF'
`timescale 1ps/1ps
module sdfcell(input a, output y);
  assign y = a;
  specify
    (a => y) = (1, 1);
  endspecify
endmodule

module top;
  logic a = 0;
  wire y;
  sdfcell dut(.a(a), .y(y));
  initial begin
    #10 a = 1;
    #10 $display("y=%b", y);
    $finish;
  end
endmodule
SVEOF

cat > cond.sdf <<'SDFEOF'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "sdfcell") (INSTANCE dut)
    (DELAY (ABSOLUTE
      (COND {a} (IOPATH a y (2) (2)))
      (COND {a,b} (IOPATH a y (3) (3)))
    )))
)
SDFEOF

cat > bad.sdf <<'SDFEOF'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "sdfcell") (INSTANCE dut)
    (DELAY (ABSOLUTE
      (IOPATH a y (1e300) (1e300))
    )))
)
SDFEOF

nvc -a cell.sv
nvc -e --sdf=cond.sdf top >cond.log 2>&1
nvc -r top >run.log 2>&1
grep -q '^y=1$' run.log

if nvc -e --sdf=bad.sdf top >bad.log 2>&1; then
  echo "expected out-of-range SDF delay to be rejected"
  exit 1
fi
grep -q 'SDF delay value is out of range' bad.log
