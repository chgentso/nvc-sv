set -xe

# With NVC_JIT_CACHE_DRAIN the functions still queued for compilation when
# the simulation ends are finished and stored, so the second run finds all
# of them in the cache instead of needing one more run per batch

CDIR="$(pwd)/jcache_drain"
rm -rf "$CDIR"

{
  echo "module drain1;"
  echo "  int sum, i;"
  for n in $(seq 1 40); do
    echo "  function automatic int f$n(int x);"
    echo "    return (x * $((n + 3))) ^ (x >> $((n % 5 + 1)));"
    echo "  endfunction"
  done
  echo "  initial begin"
  echo "    sum = 0;"
  echo "    for (i = 0; i < 300; i++) begin"
  for n in $(seq 1 40); do
    echo "      sum += f$n(i);"
  done
  echo "    end"
  echo "    \$display(\"sum=%0d\", sum);"
  echo "    \$finish;"
  echo "  end"
  echo "endmodule"
} > drain1.sv

nvc-sv -a drain1.sv -e drain1

export NVC_JIT_THRESHOLD=100
export NVC_JIT_ASYNC=1
export NVC_JIT_WORKERS=1
export NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$CDIR"
export NVC_JIT_CACHE_DRAIN=60

nvc-sv -r drain1 > cold.out 2> cold.log
grep -q "sum=" cold.out
grep -q "\[cache miss\]" cold.log

nvc-sv -r drain1 > warm.out 2> warm.log
diff -u cold.out warm.out
grep -q "\[cache hit\]" warm.log
if grep -q "\[cache miss\]" warm.log; then
  echo "unexpected cache miss on the warm run"
  exit 1
fi

rm -rf "$CDIR"
