set -e

# Verify wide (>64-bit) delayed assign, X/Z propagation, standalone always #delay,
# and multi-bit procedural assign/deassign cut points keep cut=0 in core and
# match islands/fast/core identically on stdout and --wave FST dumps.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY

norm() {
  fstdump "$1" | sed '/^\$date/,/^\$end/d' | awk '
    /^#[0-9]+ / {
      k = $2
      v = $0
      sub(/^#[0-9]+ +[^ ]+ +/, "", v)
      if (k in last && last[k] == v) next
      last[k] = v
    }
    { print }
  ' | LC_ALL=C sort -s -k1,1 -k2,2
}

nvc -a $TESTDIR/regress/core_cutpoint2.sv

NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e core_cutpoint2 cut2_gsr > elab_core.log 2>&1
grep -q 'region\[0\] .*core_cutpoint2\.dut:.* ff=2 .* cut=0' elab_core.log

for eng in islands fast core; do
  NVC_SV_ENGINE=$eng nvc -e core_cutpoint2 cut2_gsr > elab_${eng}.log 2>&1
  NVC_SV_ENGINE=$eng nvc -r --wave=${eng}.fst core_cutpoint2 > raw_${eng}.txt 2>&1
  grep -v -E '^(SVCORE|SVSIM)' raw_${eng}.txt > out_${eng}.txt
  norm ${eng}.fst > dump_${eng}.txt
done

diff -u out_islands.txt out_fast.txt
diff -u out_islands.txt out_core.txt
diff -u dump_islands.txt dump_core.txt
diff -u dump_fast.txt dump_core.txt

grep -q '^DONE$' out_core.txt
