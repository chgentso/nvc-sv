set -xe

# Large SVA repetition bounds are rejected cleanly before casting to int
cat > unbounded.sv <<'SVEOF'
module unbounded(input bit clk, input bit a);
  p1: assert property (@(posedge clk) a[->2147483647:$]);
endmodule
SVEOF

if nvc -a --no-save unbounded.sv --emit-formal-rtlil=unbounded.il unbounded \
     2>unbounded.err; then
  echo "expected large unbounded repetition bound to be rejected"
  exit 1
fi
grep -q 'repetition bound too large' unbounded.err

cat > bounded.sv <<'SVEOF'
module bounded(input bit clk, input bit a);
  p1: assert property (@(posedge clk) a[->1:2147483647]);
endmodule
SVEOF

if nvc -a --no-save bounded.sv --emit-formal-rtlil=bounded.il bounded \
     2>bounded.err; then
  echo "expected large bounded repetition bound to be rejected"
  exit 1
fi
grep -q 'repetition bound too large' bounded.err
