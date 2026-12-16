set -xe

# A unit of the core engine that is called fewer times than the JIT
# threshold is looked up in the code cache at its first call, by the digest
# kept with the persisted MIR, instead of being read back and interpreted

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE

CDIR="$(pwd)/jcache_cold1"
rm -rf "$CDIR"

export NVC_JIT_CACHE_DIR="$CDIR"
export NVC_JIT_LOG=1

# Every unit is compiled into the cache while the design is elaborated
NVC_SV_CORE_PRECOMPILE=all nvc-sv -a $TESTDIR/regress/svcore_cold1.sv \
    -e --sv-engine=core svcore_cold1

nvc-sv -r svcore_cold1 > warm.out 2> warm.log
grep -q "q=fd y=7e" warm.out
grep -q 'svsim_core_comb_0_4s.*\[cache hit\] \[mir\]' warm.log
grep -q 'svsim_core_ffs_0_2s.*\[cache hit\] \[mir\]' warm.log
if grep -q 'svsim_core.*\[cache miss\]' warm.log; then
  echo "unexpected cache miss"
  exit 1
fi

# Same result without the cache
NVC_JIT_CACHE=0 nvc-sv -r svcore_cold1 > interp.out 2> interp.log
diff -u warm.out interp.out

rm -rf "$CDIR"
