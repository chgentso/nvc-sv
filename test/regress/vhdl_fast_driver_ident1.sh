set -xe

# D2: one-source unresolved-or-identity-resolved nexus fast path in model.c.
# Covers 1-source std_logic/std_logic_vector & std_ulogic_vector, non-inout
# port propagation, force/release, non-zero delay, guarded disconnect,
# 2nd-source fallback, and non-identity resolution function.

nvc --std=2008 -a "$TESTDIR/regress/vhdl_fast_driver_ident1.vhd"
nvc --std=2008 -e vhdl_fast_driver_ident1

NVC_RTL_ISLANDS=off nvc --std=2008 -r vhdl_fast_driver_ident1 >ref.log 2>&1
nvc --std=2008 -r vhdl_fast_driver_ident1 >def.log 2>&1
nvc --std=2008 -r --no-island-fast vhdl_fast_driver_ident1 >nofast.log 2>&1

grep -q 'PASS vhdl_fast_driver_ident1' ref.log
diff -u ref.log def.log
diff -u ref.log nofast.log
