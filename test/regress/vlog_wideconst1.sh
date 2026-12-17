set -e

# A constant wider than 64 bits whose value fits is an ordinary bound and one
# whose value does not fit is a range which is too large

cat > wide.sv <<'EOS'
(* note = 65536'h0 *)
module wide;
  logic [7:65536'h0] a;
  initial begin
    a = 8'h5a;
    $display("%0d %h", $bits(a), a);
  end
endmodule
EOS

cat > big.sv <<'EOS'
module big;
  int arr [65'h1_0000_0000_0000_0000];
endmodule
EOS

nvc -a wide.sv -e wide -r > out.txt
grep "8 5a" out.txt

nvc -a big.sv > err.txt 2>&1 && exit 1
grep "sorry, range .* has more elements than the maximum supported" err.txt
echo PASSED
