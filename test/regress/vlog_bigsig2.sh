set -e

# A declaration with more than 2^31 bits is rejected cleanly

cat > big.sv <<'EOS'
module big;
  bit [7:0] mem [0:786431999];
  initial begin
    mem[5] = 8'hab;
    $display("%h", mem[5]);
  end
endmodule
EOS

nvc --std=2019 -a big.sv
nvc -e --sparse-threshold=0 big > out.txt 2>&1 && exit 1
grep "sorry, 'mem' has 6291456000 bits which is greater than the maximum" out.txt
echo PASSED
