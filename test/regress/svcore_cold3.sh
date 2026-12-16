set -xe

# The code that the JIT workers make for a unit of the core engine that
# was only interpreted is not optimised, which is many times cheaper.  A
# run that loads it and then calls it often compiles the unit again the
# usual way, and later runs take that code.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE

CDIR="$(pwd)/jcache_cold3"
rm -rf "$CDIR"

export NVC_JIT_LOG=1
export NVC_JIT_ASYNC=1
export NVC_SV_CORE_PRECOMPILE=0

nvc-sv -a $TESTDIR/regress/svcore_cold3.sv -e --sv-engine=core svcore_cold3

# What a long run prints without any cached code
NVC_JIT_CACHE_DIR="$(pwd)/jcache_ref" NVC_JIT_WORKERS=0 \
    nvc-sv -r svcore_cold3 +n=300 > ref.out 2> ref.log
grep -q "q=" ref.out

export NVC_JIT_CACHE_DIR="$CDIR"

# Short run: the units stay cold and are compiled without optimisation
NVC_JIT_WORKERS=2 NVC_JIT_CACHE_DRAIN=60 \
    nvc-sv -r svcore_cold3 > cold.out 2> cold.log
grep -q 'svsim_core_comb_0_4s.*O0 cold.*\[cache miss\]' cold.log

# Long run: the cold code is loaded, found hot and replaced
NVC_JIT_WORKERS=2 NVC_JIT_CACHE_DRAIN=60 \
    nvc-sv -r svcore_cold3 +n=300 > hot.out 2> hot.log
diff -u ref.out hot.out
grep -q 'svsim_core_comb_0_2s.*\[cache hit\] \[cold\] \[mir\]' hot.log
grep -q 'svsim_core_comb_0_2s.* is hot: recompiling with optimisation' hot.log
grep 'svsim_core_comb_0_2s.*\[cache miss\]' hot.log > hot.miss
! grep -q 'O0' hot.miss

# The next long run starts with the optimised code
NVC_JIT_WORKERS=2 nvc-sv -r svcore_cold3 +n=300 > again.out 2> again.log
diff -u ref.out again.out
grep -q 'svsim_core_comb_0_2s.*\[cache hit\]' again.log
! grep -q 'svsim_core_comb_0_2s.*\[cold\]' again.log
! grep -q 'svsim_core_comb_0_2s.*\[cache miss\]' again.log

rm -rf "$CDIR" "$(pwd)/jcache_ref"
