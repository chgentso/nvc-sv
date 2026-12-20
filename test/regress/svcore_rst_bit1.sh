set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY

nvc -a $TESTDIR/regress/svcore_rst_bit1.sv

NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e svcore_rst_bit1 > dump_core.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' dump_core.log
grep -q '\.k\[3\] posedge' dump_core.log

for eng in islands fast core; do
  NVC_SV_ENGINE=$eng nvc -e svcore_rst_bit1 > elab_${eng}.log 2>&1
  NVC_SV_ENGINE=$eng nvc -r svcore_rst_bit1 > raw_${eng}.txt 2>&1
  grep -v -E '^(SVCORE|SVSIM)' raw_${eng}.txt > out_${eng}.txt
done

diff -u out_islands.txt out_fast.txt
diff -u out_islands.txt out_core.txt
grep -q '^RST q_concat=c3 q_extract=a5 q_part=3c$' out_core.txt
grep -q '^INC q_concat=c4 q_extract=a6 q_part=3d$' out_core.txt
grep -q '^DONE$' out_core.txt
