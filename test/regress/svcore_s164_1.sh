#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY
unset NVC_THREADS NVC_SIM_THREADS NVC_SV_CORE_4S NVC_SVCORE_VERIFY_LLVM
unset NVC_SVCORE_TIER2 NVC_SVCORE_LLVM NVC_SVCORE_INTERP NVC_SV_CORE_NOOPT
unset NVC_JIT_THRESHOLD

export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

# 1. Reference islands output
nvc --work=wi -a $TESTDIR/regress/svcore_s164_1.sv -e --sv-engine=islands svcore_s164_1
nvc --work=wi -r svcore_s164_1 > ref.out 2>&1
grep -q '^OK$' ref.out

# 2. Core engine with optimizer
nvc --work=wc -a $TESTDIR/regress/svcore_s164_1.sv -e --sv-engine=core svcore_s164_1
nvc --work=wc -r svcore_s164_1 > core_def.out 2>&1
grep -q '^OK$' core_def.out

NVC_SV_CORE_4S=1 NVC_SVCORE_TIER2=0 NVC_SVCORE_LLVM=0 NVC_SVCORE_INTERP=1 \
  nvc --work=wc -r svcore_s164_1 > core_i4s.out 2>&1
grep -q '^OK$' core_i4s.out

NVC_SV_CORE_4S=1 NVC_SVCORE_VERIFY_LLVM=1 \
  nvc --work=wc -r svcore_s164_1 > core_v4s.out 2>&1
grep -q '^OK$' core_v4s.out

NVC_SVCORE_VERIFY_LLVM=1 NVC_JIT_THRESHOLD=0 \
  nvc --work=wc -r svcore_s164_1 > core_v0.out 2>&1
grep -q '^OK$' core_v0.out

# 3. Core engine without optimizer (core-bc.c must still not mark DIV/MOD/OOB EXTRACT 2s)
NVC_SV_CORE_NOOPT=1 \
  nvc --work=wn -a $TESTDIR/regress/svcore_s164_1.sv -e --sv-engine=core svcore_s164_1
NVC_SV_CORE_4S=1 NVC_SVCORE_TIER2=0 NVC_SVCORE_LLVM=0 NVC_SVCORE_INTERP=1 \
  nvc --work=wn -r svcore_s164_1 > noopt_i4s.out 2>&1
grep -q '^OK$' noopt_i4s.out

NVC_SVCORE_VERIFY_LLVM=1 \
  nvc --work=wn -r svcore_s164_1 > noopt_v.out 2>&1
grep -q '^OK$' noopt_v.out
