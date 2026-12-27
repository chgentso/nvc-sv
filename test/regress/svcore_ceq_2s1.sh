#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
unset NVC_THREADS NVC_SIM_THREADS NVC_SV_CORE_4S NVC_SVCORE_VERIFY_LLVM

# 1. Clean 2-state run: CBC_CEQ/CBC_CNEQ against X/Z constants must execute
#    with ZERO bails in both LLVM and interpreter-verified modes.
nvc -a $TESTDIR/regress/svcore_ceq_2s1.sv
NVC_SV_ENGINE=core nvc -e svcore_ceq_2s1_clean_tb > elab_clean.log 2>&1

NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SVCORE_VERIFY_LLVM=1 \
  nvc -r svcore_ceq_2s1_clean_tb > clean.txt 2> clean.err
grep -q '^CLEAN_OK$' clean.txt
grep 'SVCORE-RT:' clean.txt | head -n 1 > clean_stats.txt
if ! grep -q 'comb=(2s=[0-9]* 4s=[0-9]* bails=0 ' clean_stats.txt; then
  echo "FAIL: unexpected comb bail in clean 2-state run:"
  cat clean.txt
  exit 1
fi
if ! grep -q 'ff=(2s=[0-9]* 4s=[0-9]* bails=0 ' clean_stats.txt; then
  echo "FAIL: unexpected ff bail in clean 2-state run:"
  cat clean.txt
  exit 1
fi

# 2. Dynamic 4-state stimulus + both-operand X/Z constants: must bail cleanly
#    to _4s and match exact case-equality semantics.
NVC_SV_ENGINE=core nvc -e svcore_ceq_2s1 > elab_xz.log 2>&1
NVC_SV_ENGINE=core NVC_SV_CORE_STATS=1 NVC_SVCORE_VERIFY_LLVM=1 \
  nvc -r svcore_ceq_2s1 > xz.txt 2> xz.err
grep -q '^XZ_OK$' xz.txt
