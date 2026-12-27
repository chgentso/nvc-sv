#!/bin/sh
set -xe

# Stress test for VHDL DCE, mspace_gc (small -H 2m heap), LLVM JIT TLAB
# alloc/MACRO_TRIM, deep delta loops, null ranges (0 downto 1), unconstrained
# ports, and 192-bit wide vectors across --vhdl-engine=off, default, and core
# (headless and --wave).

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_SIM_THREADS

mkdir -p d_off d_def d_core

(cd d_off
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_gc_tlab_stress1.vhd"
 nvc --std=2008 --vhdl-engine=off --rtl-islands=off -e vhdl_gc_tlab_stress1
 nvc -H 2m --std=2008 -r vhdl_gc_tlab_stress1 2>&1 | grep -v '^\*\* Debug:' > ../off.log
)

(cd d_def
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_gc_tlab_stress1.vhd"
 nvc --std=2008 -e vhdl_gc_tlab_stress1
 nvc -H 2m --std=2008 -r vhdl_gc_tlab_stress1 2>&1 | grep -v '^\*\* Debug:' > ../def.log
)

(cd d_core
 nvc --std=2008 -a "$TESTDIR/regress/vhdl_gc_tlab_stress1.vhd"
 nvc --std=2008 --vhdl-engine=core -e vhdl_gc_tlab_stress1
 nvc -H 2m --std=2008 -r --threads=1 vhdl_gc_tlab_stress1 2>&1 | grep -v '^\*\* Debug:' > ../core1.log
 nvc -H 2m --std=2008 -r --threads=4 vhdl_gc_tlab_stress1 2>&1 | grep -v '^\*\* Debug:' > ../core4.log
 nvc -H 2m --std=2008 -r --threads=4 --wave=../gc.fst --format=fst vhdl_gc_tlab_stress1 2>&1 | grep -v '^\*\* Debug:' > ../wave.log
)

diff -u off.log def.log
diff -u off.log core1.log
diff -u off.log core4.log
diff -u off.log wave.log
test -s gc.fst
grep -q 'FINAL dig=.* nlen=0' off.log
