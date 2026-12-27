set -xe

cat > design.sv <<'SVEOF'
module cov;
  logic a, b;
  initial begin
    a = 0;
    b = 0;
    #1 a = 1;
    b = 1;
    #1 $finish;
  end
endmodule
SVEOF

cat > ef.txt <<'EFEOF'
exclude WORK.COV.A.* exclude WORK.COV.B.*
fold WORK.COV WORK.COV
EFEOF

nvc -a design.sv
nvc -e --cover=toggle cov
nvc -r cov
nvc --cover-report --exclude-file ef.txt -o excl cov.ncdb > report.log 2>&1

grep -q "excluding toggle: 'WORK.cov.a.BIN_1_TO_0'" report.log
grep -q "excluding toggle: 'WORK.cov.b.BIN_1_TO_0'" report.log
! grep -q "invalid command" report.log
