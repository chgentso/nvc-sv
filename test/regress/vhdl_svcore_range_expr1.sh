#!/bin/sh
set -xe

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir -p d_off d_core

(cd d_off
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_range_expr1.vhd"
 nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_range_expr1_tb
 nvc --std=2008 -r vhdl_svcore_range_expr1_tb 2>&1 | grep -v '^\*\* Debug:' > ../off.log
)

(cd d_core
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_range_expr1.vhd"
 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_range_expr1_tb
 NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 vhdl_svcore_range_expr1_tb > ../stats1.log 2> ../core1.log
 grep -v '^\*\* Debug:' ../core1.log > ../core1_clean.log
 nvc --std=2008 -r --threads=4 vhdl_svcore_range_expr1_tb 2>&1 | grep -v '^\*\* Debug:' > ../core4.log
)

diff -u off.log core1_clean.log
diff -u off.log core4.log

grep -q 'SVCORE-VHDL: promoted=[1-9]' stats1.log
grep -q 'SEL1 dout=A5 rout=5A' off.log
grep -q 'SEL0 dout=3C rout=C3' off.log
grep -q 'RECOVER dout=5A rout=A5' off.log
grep -q 'DONE' off.log
