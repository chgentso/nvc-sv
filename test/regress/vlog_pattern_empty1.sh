set -e

# An empty assignment pattern is only the empty value of a dynamic array,
# queue or associative array

cat > t.sv <<'EOS'
module t;
  typedef struct { int a; int b; } s_t;
  typedef int q_t [$];
  bit bad1 = '{};
  bit [3:0] bad2 = '{ };
  int bad3 [2] = '{};
  localparam s_t bad4 = '{};
  localparam int L = 2;
  int bad5 [L] = '{};
  int q [$] = '{};
  int d [] = '{};
  int m [string] = '{};
  q_t q2 = '{};
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
cat err.txt
test "$(grep -c 'empty assignment pattern cannot be assigned' err.txt)" = 5
grep "'bad4'" err.txt
echo PASSED
