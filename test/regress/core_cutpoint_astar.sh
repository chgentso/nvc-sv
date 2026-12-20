set -e

# Verify always @ guard fires on a delayed event from a statement-level
# cut-point target connected through a parent wire inside svcore.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY

nvc -a $TESTDIR/regress/core_cutpoint_astar.sv

NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e core_cutpoint_astar > dump_core.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' dump_core.log

for eng in islands fast core; do
  NVC_SV_ENGINE=$eng nvc -e core_cutpoint_astar > elab_${eng}.log 2>&1
  NVC_SV_ENGINE=$eng nvc -r core_cutpoint_astar > raw_${eng}.txt 2>&1
  grep -v -E '^(SVCORE|SVSIM)' raw_${eng}.txt > out_${eng}.txt
done

diff -u out_islands.txt out_fast.txt
diff -u out_islands.txt out_core.txt
grep -q '^T=500000 out=0$' out_core.txt
grep -q '^T=1500000 out=0$' out_core.txt
grep -q '^DONE$' out_core.txt
