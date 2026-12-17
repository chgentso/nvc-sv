set -e

# A loop generate scheme whose genvar repeats a value is an error
# (IEEE 1800-2017 27.4), not an endless loop

cat > t.sv <<'EOS'
module t;
  genvar i;
  for (i = 0; i < 2; i = 1) begin : g
  end
endmodule
EOS

nvc -a t.sv
nvc -e t > err.txt 2>&1 && exit 1
grep "genvar 'i' takes the value 1 more than once" err.txt
echo PASSED
