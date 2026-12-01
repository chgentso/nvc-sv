set -xe

# Verify mixed SV->VHDL->SV elaboration MIR persistence with element-by-element
# VHDL record port conversion processes (.part*) and nested Verilog shapes.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS NVC_ELAB_MIR
unset NVC_ISLAND_SPEC NVC_LOWER_VERBOSE NVC_ACCESS NVC_LOWER_THREADS

strip_debug() {
  awk '
    /^\*\* Debug:/ { skip=1; next }
    skip && /^   / { next }
    { skip=0 }
    /^\*\* Note:.*\$finish called/ { skip_note=1; next }
    skip_note && /^   (Initial|Always) procedure / { skip_note=0; next }
    { skip_note=0 }
    /^(SVSIM|writing .* waveform|JIT code footprint:|\[cache )/ { next }
    { print }
  '
}

vhd=$TESTDIR/regress/svsim_elab_mir_mixed1.vhd
sv=$TESTDIR/regress/svsim_elab_mir_mixed1.sv

export NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"
rm -rf "$NVC_JIT_CACHE_DIR"

# 1. Split -e then -r under default --access=auto (.elab.mir written & loaded)
nvc --std=2008 --work=w_auto -a $vhd $sv
nvc --std=2008 --work=w_auto -e svsim_elab_mir_mixed1
test -f w_auto/W_AUTO.SVSIM_ELAB_MIR_MIXED1.elab.mir

NVC_JIT_LOG=1 nvc --std=2008 --work=w_auto -r svsim_elab_mir_mixed1 > auto_cold.raw 2>&1
grep -q '\[cache miss\]' auto_cold.raw
strip_debug < auto_cold.raw > auto_cold.txt
grep -q '^PASSED$' auto_cold.txt

NVC_JIT_LOG=1 nvc --std=2008 --work=w_auto -r svsim_elab_mir_mixed1 > auto_warm.raw 2>&1
grep -q '\[cache hit\].*\[mir\]' auto_warm.raw
strip_debug < auto_warm.raw > auto_warm.txt
diff -u auto_cold.txt auto_warm.txt

# Also -r --access=full against persisted .elab.mir (clean fallback path)
nvc --std=2008 --work=w_auto -r --access=full svsim_elab_mir_mixed1 > auto_rfull.raw 2>&1
strip_debug < auto_rfull.raw > auto_rfull.txt
diff -u auto_cold.txt auto_rfull.txt

# 2. Split -e then -r under NVC_ACCESS=full
NVC_ACCESS=full nvc --std=2008 --work=w_full -a $vhd $sv
NVC_ACCESS=full nvc --std=2008 --work=w_full -e svsim_elab_mir_mixed1
NVC_ACCESS=full nvc --std=2008 --work=w_full -r svsim_elab_mir_mixed1 > full_split.raw 2>&1
strip_debug < full_split.raw > full_split.txt
diff -u auto_cold.txt full_split.txt

# 3. One-command -e ... -r ... under default --access=auto
nvc --std=2008 --work=w_one_auto -a $vhd $sv -e svsim_elab_mir_mixed1 -r > one_auto.raw 2>&1
strip_debug < one_auto.raw > one_auto.txt
diff -u auto_cold.txt one_auto.txt

# 4. One-command -e ... -r ... under NVC_ACCESS=full
NVC_ACCESS=full nvc --std=2008 --work=w_one_full -a $vhd $sv -e svsim_elab_mir_mixed1 -r > one_full.raw 2>&1
strip_debug < one_full.raw > one_full.txt
diff -u auto_cold.txt one_full.txt

# 5. Split -e then -r under --sv-engine=fast (exercises svsim + .elab.mir)
nvc --std=2008 --work=w_fast -a $vhd $sv
nvc --std=2008 --work=w_fast -e --sv-engine=fast svsim_elab_mir_mixed1
test -f w_fast/W_FAST.SVSIM_ELAB_MIR_MIXED1.elab.mir
nvc --std=2008 --work=w_fast -r svsim_elab_mir_mixed1 > fast_split.raw 2>&1
strip_debug < fast_split.raw > fast_split.txt
diff -u auto_cold.txt fast_split.txt
NVC_SVSIM_STATS=1 nvc --std=2008 --work=w_fast -r svsim_elab_mir_mixed1 > fast_stats.raw 2>&1
grep -q '^SVSIM: W_FAST\.SVSIM_ELAB_MIR_MIXED1_CORE#0 svsim' fast_stats.raw
strip_debug < fast_stats.raw > fast_stats.txt
diff -u auto_cold.txt fast_stats.txt

# 6. Split -e then -r under NVC_SV_ENGINE=islands and NVC_LOWER_THREADS=1
NVC_SV_ENGINE=islands NVC_LOWER_THREADS=1 \
  nvc --std=2008 --work=w_isl -a $vhd $sv
NVC_SV_ENGINE=islands NVC_LOWER_THREADS=1 \
  nvc --std=2008 --work=w_isl -e svsim_elab_mir_mixed1
test -f w_isl/W_ISL.SVSIM_ELAB_MIR_MIXED1.elab.mir
NVC_SV_ENGINE=islands NVC_LOWER_THREADS=1 \
  nvc --std=2008 --work=w_isl -r svsim_elab_mir_mixed1 > isl_split.raw 2>&1
strip_debug < isl_split.raw > isl_split.txt
diff -u auto_cold.txt isl_split.txt

rm -rf "$NVC_JIT_CACHE_DIR"
