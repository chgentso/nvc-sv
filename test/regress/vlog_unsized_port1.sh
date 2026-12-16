set -e

# A port with an empty range is an error, not a crash when it is selected

cat > t.sv <<'EOS'
module t([] din, dout);
  logic [7:0] arr;
  assign arr[7:1] = din[7:1];
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
grep "unsized packed dimension is only allowed" err.txt
echo PASSED
