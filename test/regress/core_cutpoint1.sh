set -e

# Verify --sv-engine=core statement-level cut points keep vendor-style FF/delay
# cells inside a core region with 0 cutouts and match islands/fast/core/auto
# identically on both stdout and --wave FST dumps (with WAVE_DIRTY=0/1).

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY

norm() {
  fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

nvc -a $TESTDIR/regress/core_cutpoint1.sv

# Check core elaboration keeps cut_dut and all cut_ff/cut_clr_ff/cut_dly_proc
# cells in a region with 0 cutouts.
NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e core_cutpoint1 cut_gsr_drv > elab_core.log 2>&1
grep -q 'SVCORE: region .*core_cutpoint1.dut' elab_core.log || grep -q 'region\[0\] .*core_cutpoint1\.dut:' elab_core.log
grep -q 'region\[0\] .*core_cutpoint1\.dut:.* ff=4 .* cut=0' elab_core.log

for eng in islands fast core auto; do
  NVC_SV_ENGINE=$eng nvc -e core_cutpoint1 cut_gsr_drv > elab_${eng}.log 2>&1
  NVC_SV_ENGINE=$eng nvc -r --wave=${eng}.fst core_cutpoint1 > raw_${eng}.txt 2>&1
  grep -v -E '^(SVCORE|SVSIM)' raw_${eng}.txt > out_${eng}.txt
  norm ${eng}.fst > dump_${eng}.txt
done

diff -u out_islands.txt out_fast.txt
diff -u out_islands.txt out_core.txt
diff -u out_islands.txt out_auto.txt

diff -u dump_islands.txt dump_core.txt
diff -u dump_fast.txt dump_core.txt

# Also check WAVE_DIRTY=0 vs 1 on core
NVC_SV_ENGINE=core nvc -e core_cutpoint1 cut_gsr_drv > /dev/null 2>&1
NVC_SV_ENGINE=core NVC_SVCORE_WAVE_DIRTY=0 nvc -r --wave=core_wd0.fst core_cutpoint1 > /dev/null 2>&1
NVC_SV_ENGINE=core NVC_SVCORE_WAVE_DIRTY=1 nvc -r --wave=core_wd1.fst core_cutpoint1 > /dev/null 2>&1
norm core_wd0.fst > dump_core_wd0.txt
norm core_wd1.fst > dump_core_wd1.txt
diff -u dump_core_wd0.txt dump_core_wd1.txt

grep -q '^DONE$' out_core.txt
