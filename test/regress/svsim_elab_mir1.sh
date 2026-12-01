set -xe

# Verify elaboration-time parallel MIR lowering + .elab.mir persistence,
# lazy MIR loading / precomputed hash hit, fallback on incompatible -r flags,
# stale .elab.mir unlink, and -e -r in one command.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS NVC_ELAB_MIR
unset NVC_ISLAND_SPEC NVC_LOWER_VERBOSE NVC_ACCESS

strip_debug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' -e '^writing .* waveform' || true
}

src=$TESTDIR/regress/svsim_elab_mir1.sv

# Reference output without islands (must reuse in-memory elab MIR cleanly)
NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 \
  nvc --work=woff -a $src -e --rtl-islands=off svsim_elab_mir1 -r > off.raw 2>&1
awk '/JIT code footprint:/ { n++ } END { exit (n > 1) }' off.raw
strip_debug < off.raw > off.txt
grep -q '^FINAL a=' off.txt

# Separate -e persists .elab.mir companion alongside T_ELAB
nvc --work=wm -a $src -e --sv-engine=fast svsim_elab_mir1
test -f wm/WM.SVSIM_ELAB_MIR1.elab.mir

export NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"
rm -rf "$NVC_JIT_CACHE_DIR"

# Cold -r loads .elab.mir, misses ELF cache, populates JIT cache
nvc --work=wm -r svsim_elab_mir1 > cold.raw 2>&1
grep -q '\[cache miss\]' cold.raw
strip_debug < cold.raw > cold.txt
diff -u off.txt cold.txt

# Warm -r hits JIT MIR cache directly via precomputed hashes
nvc --work=wm -r svsim_elab_mir1 > warm.raw 2>&1
grep -q '\[cache hit\].*\[mir\]' warm.raw
strip_debug < warm.raw > warm.txt
diff -u off.txt warm.txt

# Fallback paths when -r widens visibility or changes lowering
unset NVC_JIT_LOG

nvc --work=wm -r --access=full svsim_elab_mir1 > full.raw 2>&1
strip_debug < full.raw > full.txt
diff -u off.txt full.txt

nvc --work=wm -r --wave=out.fst svsim_elab_mir1 > wave.raw 2>&1
test -f out.fst
strip_debug < wave.raw > wave.txt
diff -u off.txt wave.txt

nvc --work=wm -r --no-island-spec svsim_elab_mir1 > nospec.raw 2>&1
strip_debug < nospec.raw > nospec.txt
diff -u off.txt nospec.txt

nvc --work=wm -r --no-island-fast svsim_elab_mir1 > nofast.raw 2>&1
strip_debug < nofast.raw > nofast.txt
diff -u off.txt nofast.txt

NVC_ELAB_MIR=0 nvc --work=wm -r svsim_elab_mir1 > kill.raw 2>&1
strip_debug < kill.raw > kill.txt
diff -u off.txt kill.txt

NVC_SVSIM_STATS=1 nvc --work=wm -r svsim_elab_mir1 > stats.raw 2>&1
grep -q '^SVSIM: WM\.SUB_LEAF#0 svsim' stats.raw
grep -E -q '^SVSIM-RUN: .* recovered=0$' stats.raw
strip_debug < stats.raw > stats.txt
diff -u off.txt stats.txt

# Single-command -e -r (matching and fallback)
nvc --work=w1 -a $src -e --sv-engine=fast svsim_elab_mir1 -r > c1.raw 2>&1
test -f w1/W1.SVSIM_ELAB_MIR1.elab.mir
strip_debug < c1.raw > c1.txt
diff -u off.txt c1.txt

nvc --work=w2 -a $src -e --sv-engine=fast svsim_elab_mir1 -r --access=full > c2.raw 2>&1
strip_debug < c2.raw > c2.txt
diff -u off.txt c2.txt

# Separate -e with --rtl-islands=off also persists and reuses .elab.mir
rm -rf "$NVC_JIT_CACHE_DIR"
NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 \
  nvc --work=woff2 -a $src -e --rtl-islands=off svsim_elab_mir1
test -f woff2/WOFF2.SVSIM_ELAB_MIR1.elab.mir
NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 NVC_JIT_LOG=1 \
  nvc --work=woff2 -r svsim_elab_mir1 > off_cold.raw 2>&1
strip_debug < off_cold.raw > off_cold.txt
diff -u off.txt off_cold.txt
NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 NVC_JIT_LOG=1 \
  nvc --work=woff2 -r svsim_elab_mir1 > off_warm.raw 2>&1
grep -q '\[cache hit\].*\[mir\]' off_warm.raw
strip_debug < off_warm.raw > off_warm.txt
diff -u off.txt off_warm.txt

# Stale .elab.mir is unlinked when re-elaborating with NVC_ELAB_MIR=0
NVC_ELAB_MIR=0 nvc --work=wm -e --sv-engine=fast svsim_elab_mir1
test ! -e wm/WM.SVSIM_ELAB_MIR1.elab.mir

rm -rf "$NVC_JIT_CACHE_DIR"
