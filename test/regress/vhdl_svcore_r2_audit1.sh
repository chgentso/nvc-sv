#!/bin/sh
set -xe

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir -p d_off d_core d_fast_wave

(cd d_off
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_r2_audit1.vhd"
 nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_r2_audit1_tb
 nvc --std=2008 -r vhdl_svcore_r2_audit1_tb 2>&1 | grep -v '^\*\* Debug:' > ../off.log
)

(cd d_core
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_r2_audit1.vhd"
 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_r2_audit1_tb
 NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 vhdl_svcore_r2_audit1_tb > ../stats1.log 2> ../core1.log
 grep -v '^\*\* Debug:' ../core1.log > ../core1_clean.log
 nvc --std=2008 -r --threads=4 vhdl_svcore_r2_audit1_tb 2>&1 | grep -v '^\*\* Debug:' > ../core4.log
)

# P1-R2-5: --sv-engine=fast --vhdl-engine=core -e followed by -r --wave
# must re-lower (OPT_VHDL_ENGINE included in mir_persist_fp_t / MIR_FP_ACCESS_SPECS)
(cd d_fast_wave
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_r2_audit1.vhd"
 nvc --std=2008 --sv-engine=fast --vhdl-engine=core -e vhdl_svcore_r2_audit1_tb
 nvc --std=2008 -r --wave=../r2_fast.fst --format=fst vhdl_svcore_r2_audit1_tb 2>&1 | grep -v '^\*\* Debug:' > ../fast_wave.log
)

diff -u off.log core1_clean.log
diff -u off.log core4.log
diff -u off.log fast_wave.log
test -s r2_fast.fst

# Verify real promotion + demotion + re-promotion occurred
grep -q 'SVCORE-VHDL: promoted=[2-9]' stats1.log
grep -q 'demoted=[1-9]' stats1.log
grep -q 'DONE' off.log
