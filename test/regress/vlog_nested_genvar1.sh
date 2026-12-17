set -e

# Two nested loop generate constructs cannot use the same genvar
# (IEEE 1800-2017 27.4)

cat > t.sv <<'EOS'
module t;
  genvar i;
  for (i = 0; i < 2; i = i + 1) begin : outer
    for (i = 0; i < 2; i = i + 1) begin : inner
    end
  end
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
grep "genvar 'i' is already the index of an enclosing loop" err.txt
echo PASSED
