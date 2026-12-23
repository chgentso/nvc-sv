set -e

# A method of the result of a call to a function which is not declared

cat > t.sv <<'EOS'
module t;
  initial $display(status().name());
endmodule
EOS

nvc -a t.sv
nvc -e t > err.txt 2>&1 && exit 1
grep "no visible declaration for 'status'" err.txt
echo PASSED
