set -xe

# The units of the core engine that a run had to interpret are compiled
# into the code cache by the JIT workers when they have nothing else to
# do, so the next run finds them there although they never became hot

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE

CDIR="$(pwd)/jcache_cold2"
rm -rf "$CDIR"

export NVC_JIT_CACHE_DIR="$CDIR"
export NVC_JIT_LOG=1
export NVC_JIT_ASYNC=1
export NVC_SV_CORE_PRECOMPILE=0

nvc-sv -a $TESTDIR/regress/svcore_cold1.sv -e --sv-engine=core svcore_cold1

# Cold run: nothing is called often enough to be compiled as hot
NVC_JIT_WORKERS=2 NVC_JIT_CACHE_DRAIN=60 \
    nvc-sv -r svcore_cold1 > cold.out 2> cold.log
grep -q "q=fd y=7e" cold.out
grep -q 'svsim_core_comb_0_4s.*O0 cold.*\[cache miss\]' cold.log
test ! -f "$CDIR/hints"

nvc-sv -r svcore_cold1 > warm.out 2> warm.log
diff -u cold.out warm.out
grep -q 'svsim_core_comb_0_4s.*\[cache hit\] \[cold\] \[mir\]' warm.log
grep -q 'svsim_core_ffs_0_2s.*\[cache hit\] \[cold\] \[mir\]' warm.log
if grep -q 'svsim_core.*\[cache miss\]' warm.log; then
  echo "unexpected cache miss on the warm run"
  exit 1
fi

# Without worker threads nothing is compiled in the background
rm -rf "$CDIR"
NVC_JIT_WORKERS=0 nvc-sv -r svcore_cold1 > serial.out 2> serial.log
diff -u cold.out serial.out
if grep -q 'svsim_core.*\[cache' serial.log; then
  echo "unexpected compile without workers"
  exit 1
fi

rm -rf "$CDIR"
