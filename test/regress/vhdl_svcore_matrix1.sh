#!/bin/sh
set -xe

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir -p d_off d_core

(cd d_off
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_matrix1.vhd"
 nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_matrix1_tb
 nvc --std=2008 -r vhdl_svcore_matrix1_tb 2>&1 | grep -v '^\*\* Debug:' > ../off.log
)

(cd d_core
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_matrix1.vhd"
 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_matrix1_tb
 NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 vhdl_svcore_matrix1_tb > ../stats1.log 2> ../core1.log
 grep -v '^\*\* Debug:' ../core1.log > ../core1_clean.log
 nvc --std=2008 -r --threads=4 vhdl_svcore_matrix1_tb 2>&1 | grep -v '^\*\* Debug:' > ../core4.log
 nvc --std=2008 -r --threads=4 --wave=../matrix1.fst --format=fst vhdl_svcore_matrix1_tb 2>&1 | grep -v '^\*\* Debug:' > ../wave.log
)

diff -u off.log core1_clean.log
diff -u off.log core4.log
diff -u off.log wave.log
test -s matrix1.fst

# Verify real promotion and execution in CORE_REG_VHDL (not locked in Mode B)
grep -q 'SVCORE-VHDL: promoted=[1-9]' stats1.log
grep -qE 'ff=\(2s=[1-9]' stats1.log
grep -qE 'active=[1-9]' stats1.log

# Spot-check key invariants from the audit
grep -q 'SAME_DELTA_X sd=XX' off.log
grep -q 'FORCED fi=AA' off.log
