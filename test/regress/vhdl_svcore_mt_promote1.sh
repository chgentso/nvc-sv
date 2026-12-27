#!/bin/sh
set -xe

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir -p d_off d_core

(cd d_off
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_mt_promote1.vhd"
 nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_mt_promote1_tb
 nvc --std=2008 -r vhdl_svcore_mt_promote1_tb 2>&1 | grep -v '^\*\* Debug:' > ../off.log
)

(cd d_core
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_mt_promote1.vhd"
 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_mt_promote1_tb
 NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 vhdl_svcore_mt_promote1_tb > ../stats1.log 2> ../core1.log
 grep -v '^\*\* Debug:' ../core1.log > ../core1_clean.log
 NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=4 vhdl_svcore_mt_promote1_tb > ../stats4.log 2> ../core4.log
 grep -v '^\*\* Debug:' ../core4.log > ../core4_clean.log
 nvc --std=2008 -r --threads=4 --wave=../mt_promote1.fst --format=fst vhdl_svcore_mt_promote1_tb 2>&1 | grep -v '^\*\* Debug:' > ../wave.log
)

diff -u off.log core1_clean.log
diff -u off.log core4_clean.log
diff -u off.log wave.log
test -s mt_promote1.fst

# Must promote, demote, re-promote, and execute real FF/active steps at both T=1 and T=4
grep -qE 'SVCORE-VHDL: promoted=[2-9]|promoted=[1-9][0-9]' stats1.log
grep -qE 'demoted=[1-9]' stats1.log
grep -qE 'ff=\(2s=[1-9]' stats1.log
grep -qE 'active=[1-9]' stats1.log

grep -qE 'SVCORE-VHDL: promoted=[2-9]|promoted=[1-9][0-9]' stats4.log
grep -qE 'demoted=[1-9]' stats4.log
grep -qE 'ff=\(2s=[1-9]' stats4.log
grep -qE 'active=[1-9]' stats4.log
