set -xe

# A function that was hot in an earlier run is loaded from the JIT cache at
# its first call instead of being interpreted until it is hot again; the
# initial block is called once and becomes hot through its loop iterations

CDIR="$(pwd)/jcache_hot"
rm -rf "$CDIR"

cat >hot1.sv <<'EOF2'
module hot1;
  logic [7:0] mem [65536];
  int sum, i;

  function automatic int mix(int x);
    return (x * 7) ^ (x >> 3);
  endfunction

  initial begin
    for (i = 0; i < 65536; i++)
      mem[i] = 8'(mix(i));
    sum = 0;
    for (i = 0; i < 65536; i++)
      sum += mem[i];
    $display("sum=%0d", sum);
    $finish;
  end
endmodule
EOF2

nvc-sv -a hot1.sv -e hot1

export NVC_JIT_THRESHOLD=100
export NVC_JIT_ASYNC=0
export NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$CDIR"

# Cold run: mix is compiled once it has been called often enough
nvc-sv -r hot1 > cold.out 2> cold.log
grep -q "sum=8355840" cold.out
grep -q "mix.*\[cache miss\]" cold.log
grep -q "initial.*\[cache miss\]" cold.log
test -f "$CDIR/hints"

# Warm run: compiled code from the first call
nvc-sv -r hot1 > warm.out 2> warm.log
diff -u cold.out warm.out
grep -q "mix.*\[cache hit\] \[was hot\]" warm.log
grep -q "initial.*\[cache hit\] \[was hot\]" warm.log
if grep -q "\[cache miss\]" warm.log; then
  echo "unexpected cache miss on the warm run"
  exit 1
fi

# Same result in the interpreter
NVC_JIT_THRESHOLD=0 NVC_JIT_CACHE=0 nvc-sv -r hot1 > interp.out 2> interp.log
diff -u cold.out interp.out

# Clearing the cache removes the hints too
nvc-sv --jit-cache-dir="$CDIR" --jit-cache=clear
test ! -f "$CDIR/hints"

rm -rf "$CDIR"
