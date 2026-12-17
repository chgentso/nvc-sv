set -xe

# Specialized generate-for blocks with unique case/if and local variables
# must not leave dangling scratch-arena object pointers in MIR_OP_DEBUG_LOCUS
# or objmap across parallel elaboration-time lowering and .elab.mir persistence.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS NVC_ELAB_MIR
unset NVC_ISLAND_SPEC NVC_LOWER_VERBOSE NVC_ACCESS NVC_LOWER_THREADS

strip_debug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' -e '^writing .* waveform' || true
}

nodelta() {
  sed -e 's/\(ns\|ms\|ps\|fs\)+[0-9]*:/\1:/'
}

src=$TESTDIR/regress/svsim_elab_mir2.sv

nvc --work=woff -a $src -e --rtl-islands=off svsim_elab_mir2 -r > off.raw 2>&1
strip_debug < off.raw > off.txt
grep -q '^t1 y=11,15,21,25$' off.txt
grep -q 'unique case violation' off.txt
grep -q 'unique if violation' off.txt
nodelta < off.txt | LC_ALL=C sort > off.norm

export NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"

for eng in auto fast; do
  rm -rf "$NVC_JIT_CACHE_DIR"
  NVC_ELAB_MIR=0 nvc --work=w_ref_${eng} -a $src -e --sv-engine=$eng svsim_elab_mir2 -r > ref_${eng}.raw 2>&1
  strip_debug < ref_${eng}.raw > ref_${eng}.txt

  rm -rf "$NVC_JIT_CACHE_DIR"
  w="w_${eng}"
  NVC_LOWER_THREADS=2 nvc --work=$w -a $src -e --sv-engine=$eng svsim_elab_mir2
  W=$(echo "$w" | tr a-z A-Z)
  test -f "$w/$W.SVSIM_ELAB_MIR2.elab.mir"

  nvc --work=$w -r --access=auto svsim_elab_mir2 > cold_${eng}.raw 2>&1
  strip_debug < cold_${eng}.raw > cold_${eng}.txt
  diff -u ref_${eng}.txt cold_${eng}.txt
  (nodelta < cold_${eng}.txt | LC_ALL=C sort) > ps1.tmp || true
  diff -u off.norm ps1.tmp

  nvc --work=$w -r --access=auto svsim_elab_mir2 > warm_${eng}.raw 2>&1
  grep -q '\[cache hit\].*\[mir\]' warm_${eng}.raw
  strip_debug < warm_${eng}.raw > warm_${eng}.txt
  diff -u ref_${eng}.txt warm_${eng}.txt
done

rm -rf "$NVC_JIT_CACHE_DIR"
