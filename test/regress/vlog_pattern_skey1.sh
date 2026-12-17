set -e

# A key in an assignment pattern for a structure, also for a member which
# is a structure, is a member name, a type or default

cat > t.sv <<'EOS'
module t;
  typedef struct { int a; int b; } s_t;
  typedef struct { s_t in; int c; } o_t;
  localparam s_t bad1 = '{0: 1, b: 2};
  o_t arr [1];
  s_t good [2] = '{0: '{1, 2}, 1: '{a: 3, b: 4}};
  initial arr[0] = '{in: '{a: 1, 5: 2}, c: 3};
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
cat err.txt
test "$(grep -c 'struct assignment pattern key must be a member name' err.txt)" = 2
echo PASSED
