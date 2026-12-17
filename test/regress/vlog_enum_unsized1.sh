set -e

# The base type of an enumeration cannot have an unsized dimension

cat > t.sv <<'EOS'
module t;
  typedef enum [] {A, B, C} e1_t;
  typedef enum logic [] {D, E} e2_t;
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
cat err.txt
test "$(grep -c 'base type of an enumeration cannot have an unsized' err.txt)" = 2
echo PASSED
