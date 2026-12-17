set -e

# A call in a program of a subroutine which is not declared anywhere

cat > t.sv <<'EOS'
program main;
  initial increment();
endprogram
EOS

nvc -a t.sv
nvc -e main > err.txt 2>&1 && exit 1
grep "no visible declaration for 'increment'" err.txt
echo PASSED
