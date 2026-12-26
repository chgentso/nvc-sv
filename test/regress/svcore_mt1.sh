set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
unset NVC_SIM_THREADS

nvc -a $TESTDIR/regress/svcore_mt1.sv

# Elaborate once; .elab.mir must be reused across --threads=1,2,4,8
NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e svcore_mt1 > elab.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' elab.log

for t in 1 2 4 8; do
  NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
    nvc -r --threads=$t svcore_mt1 > raw_t${t}.txt 2> err_t${t}.txt
  if grep -q 'not used' err_t${t}.txt; then
    echo "FAIL: .elab.mir was not reused at --threads=$t"
    cat err_t${t}.txt
    exit 1
  fi
  grep -v -E '^(SVCORE|SVSIM)' raw_t${t}.txt > out_t${t}.txt
  if [ "$t" -gt 1 ]; then
    grep -q 'SVCORE-MT: region\[0\]' raw_t${t}.txt
    diff -u out_t1.txt out_t${t}.txt
  fi
done

# Verify --wave (FST) works cleanly under --threads=4
NVC_SV_ENGINE=core NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc -r --threads=4 --wave=wave_t4.fst --format=fst svcore_mt1 > raw_wave.txt 2> err_wave.txt
grep -v -E '^(SVCORE|SVSIM)' raw_wave.txt > out_wave.txt
diff -u out_t1.txt out_wave.txt
test -s wave_t4.fst

grep -q '^DONE$' out_t1.txt
