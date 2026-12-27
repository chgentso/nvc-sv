#!/bin/sh
set -xe

unset NVC_FAST_COMPILE NVC_JIT_TIER2 NVC_SV_ENGINE NVC_JIT_CACHE_DIR NVC_LLVM_VERBOSE
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1
export NVC_JIT_CACHE_DIR="$PWD/jcache"
export NVC_JIT_CACHE_DRAIN=30
export NVC_LLVM_VERBOSE=1
rm -rf "$NVC_JIT_CACHE_DIR"

nvc --work=w -a $TESTDIR/regress/cli_fast_compile1.sv \
    -e --sv-engine=core cli_fast_compile1

# 1. Cold --fast-compile run must NOT populate normal -O2 MIR cache entries.
nvc --work=w --jit-cache=on --fast-compile \
    -r --fast-compile cli_fast_compile1 > fc.raw 2>&1

# 2. First normal run must miss the -O2 key (not load --fast-compile's -O0).
nvc --work=w --jit-cache=on \
    -r cli_fast_compile1 > norm1.raw 2>&1

# 3. Second normal run should hit the -O2 cache populated by step 2.
nvc --work=w --jit-cache=on \
    -r cli_fast_compile1 > norm2.raw 2>&1

grep -o 'ACC [0-9a-f]*' fc.raw    > fc.out
grep -o 'ACC [0-9a-f]*' norm1.raw > norm1.out
grep -o 'ACC [0-9a-f]*' norm2.raw > norm2.out
test -s fc.out
diff -u fc.out norm1.out
diff -u fc.out norm2.out

# Verify step 1 did not poison step 2 with a cached -O0 MIR entry, and step 2
# populated the cache so step 3 did not recompile.
grep -q 'wrote LLVM IR for .*\$svsim_core_.*_2s' norm1.raw
! grep -q 'wrote LLVM IR for ' norm2.raw
