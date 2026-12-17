set -e

# The initial value of a variable is checked as an assignment

cat > t.sv <<'EOS'
module t;
  chandle h = 0;
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
grep "value of type 'integral' is not compatible with 'chandle'" err.txt
echo PASSED
