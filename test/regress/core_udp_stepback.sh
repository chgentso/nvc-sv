set -e

# Verify that self-reading sequential UDP backward edges across step words
# match across islands/fast/core (no spurious X from mixed old/new state).

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY

nvc -a $TESTDIR/regress/core_udp_stepback.sv

NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e core_udp_stepback > dump_core.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' dump_core.log

for eng in islands fast core; do
  NVC_SV_ENGINE=$eng nvc -e core_udp_stepback > elab_${eng}.log 2>&1
  NVC_SV_ENGINE=$eng nvc -r core_udp_stepback > raw_${eng}.txt 2>&1
  grep -v -E '^(SVCORE|SVSIM)' raw_${eng}.txt > out_${eng}.txt
done

diff -u out_islands.txt out_fast.txt
diff -u out_islands.txt out_core.txt
grep -q '^DONE$' out_core.txt
