#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
unset NVC_SIM_THREADS NVC_SV_ENGINE

# Kernel reference (--rtl-islands=off)
nvc --work=w_ref -a $TESTDIR/regress/svcore_mt_stress1.sv
nvc --work=w_ref -e --rtl-islands=off svcore_mt_stress1
nvc --work=w_ref -r svcore_mt_stress1 > ref.raw 2> ref.err
tr -d '\r' < ref.raw > ref.txt

# Elaborate once with svcore; verify lowering succeeded
nvc --work=w_core -a $TESTDIR/regress/svcore_mt_stress1.sv
NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 \
  nvc --work=w_core -e svcore_mt_stress1 > elab.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' elab.log

# Compare T=1, T=2, T=4 (MT forced) against kernel reference
for t in 1 2 4; do
  NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
    nvc --work=w_core -r --threads=$t svcore_mt_stress1 > raw_t${t}.bin 2> err_t${t}.txt
  tr -d '\r' < raw_t${t}.bin > raw_t${t}.txt
  grep -v -E '^(SVCORE|SVSIM)' raw_t${t}.txt > out_t${t}.txt
  diff -u ref.txt out_t${t}.txt
  if [ "$t" -gt 1 ]; then
    grep -q 'SVCORE-MT: region\[0\]' raw_t${t}.txt
  fi
done

# Headless vs --wave (FST) parity under --threads=4
NVC_SV_ENGINE=core NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc --work=w_core -r --threads=4 --wave=wave_t4.fst --format=fst svcore_mt_stress1 \
  > raw_wave.bin 2> err_wave.txt
tr -d '\r' < raw_wave.bin > raw_wave.txt
grep -v -E '^(SVCORE|SVSIM)' raw_wave.txt > out_wave.txt
diff -u ref.txt out_wave.txt
test -s wave_t4.fst

grep -q '^DONE$' ref.txt
