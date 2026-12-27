#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
unset NVC_SIM_THREADS NVC_SV_ENGINE NVC_SV_CORE_MT_FORCE NVC_SV_CORE_MT_MIN_NS
unset NVC_SV_CORE_MT_WARMUP NVC_SV_CORE_MT_SPIN_NS

nvc -a $TESTDIR/regress/svcore_mt_lazy1.sv
NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e svcore_mt_lazy1 > elab.log 2>&1
grep -q 'SVCORE-SCHED: 1/1 regions ok' elab.log

# 1. Short run (20 cycles < 64 warmup): MUST stay lazy-bypassed (no MT build/pool)
NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 \
  nvc -r --threads=4 svcore_mt_lazy1 +CYCLES=20 > short_t4.txt 2> short_t4.err
grep -v -E '^(SVCORE|SVSIM)' short_t4.txt > short_t4.out
NVC_SV_ENGINE=core \
  nvc -r --threads=1 svcore_mt_lazy1 +CYCLES=20 > short_t1.txt 2> short_t1.err
grep -v -E '^(SVCORE|SVSIM)' short_t1.txt > short_t1.out
diff -u short_t1.out short_t4.out
grep -q 'SVCORE-MT: region\[0\] lazy-bypass' short_t4.txt
if grep -q 'SVCORE-MT: region\[0\] threads=' short_t4.txt; then
  echo "FAIL: short run eagerly built SVCORE-MT schedule"
  cat short_t4.txt
  exit 1
fi

# 2. Long run (220 cycles) with MIN_NS=0 forced off via warmup=32, min_ns=1:
#    Must stay ST before warmup, then create MT lazily, and match T=1 bit-for-bit.
NVC_SV_ENGINE=core \
  nvc -r --threads=1 svcore_mt_lazy1 +CYCLES=220 > long_t1.txt 2> long_t1.err
grep -v -E '^(SVCORE|SVSIM)' long_t1.txt > long_t1.out

for t in 2 4; do
  NVC_JIT_ASYNC=0 NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SV_CORE_MT_WARMUP=32 NVC_SV_CORE_MT_MIN_NS=1 \
    nvc -r --threads=$t svcore_mt_lazy1 +CYCLES=220 > long_t${t}.txt 2> long_t${t}.err
  grep -v -E '^(SVCORE|SVSIM)' long_t${t}.txt > long_t${t}.out
  diff -u long_t1.out long_t${t}.out
  grep -q 'SVCORE-MT: region\[0\] threads=' long_t${t}.txt
done

# 3. Forced MT (NVC_SV_CORE_MT_FORCE=1): activates immediately on short run too
for t in 2 4; do
  NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
    nvc -r --threads=$t svcore_mt_lazy1 +CYCLES=20 > force_t${t}.txt 2> force_t${t}.err
  grep -v -E '^(SVCORE|SVSIM)' force_t${t}.txt > force_t${t}.out
  diff -u short_t1.out force_t${t}.out
  grep -q 'SVCORE-MT: region\[0\] threads=' force_t${t}.txt
done

grep -q '^DONE$' long_t1.out

# 4. Two-region lazy pool sizing (small 2-tile region activates before large
#    4-tile sibling region under --threads=4): must preserve exact FF commits
#    on all tiles and match T=1 bit-for-bit.
NVC_SV_ENGINE=core NVC_SV_CORE_DUMP=1 nvc -e svcore_mt_lazy1_multi > multi_elab.log 2>&1
grep -q 'SVCORE-SCHED: 2/2 regions ok' multi_elab.log

NVC_SV_ENGINE=core \
  nvc -r --threads=1 svcore_mt_lazy1_multi > multi_t1.txt 2> multi_t1.err
grep -v -E '^(SVCORE|SVSIM)' multi_t1.txt > multi_t1.out

NVC_JIT_ASYNC=0 NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SV_CORE_MT_WARMUP=16 NVC_SV_CORE_MT_MIN_NS=1 \
  nvc -r --threads=4 svcore_mt_lazy1_multi > multi_t4.txt 2> multi_t4.err
grep -v -E '^(SVCORE|SVSIM)' multi_t4.txt > multi_t4.out
diff -u multi_t1.out multi_t4.out
grep -q 'threads=2 ' multi_t4.txt
grep -q 'threads=4 ' multi_t4.txt
grep -q '^MULTI_DONE$' multi_t1.out
