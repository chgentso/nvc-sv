set -e

# The argument of $bits or an array query cannot name a scope

cat > t.sv <<'EOS'
module top;
  localparam width = $bits(top);
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
grep "argument of '\$bits' must be an expression or a data type but 'top' is" err.txt
echo PASSED
