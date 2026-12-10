set -xe

# D1: direct VHDL island output publish via sched_island_publish.
# Verifies narrow (inline <=8B) and wide (>8B) outputs, exact delta stamps
# ('event/'active), output port propagation, force/release, and inout/multi-source
# fallback across default, --no-island-fast, NVC_ISLAND_SPEC=0, and NVC_RTL_ISLANDS=off.

nvc --std=2008 -a "$TESTDIR/regress/vhdl_island_direct_pub1.vhd"
NVC_DUMP_ISLANDS=1 nvc --std=2008 -e vhdl_island_direct_pub1 >dump.log 2>&1

grep -q 'VHDL_ISLAND_ELAB: WORK.VHDL_ISLAND_DIRECT_PUB1.DUT islands=1' dump.log

NVC_RTL_ISLANDS=off nvc --std=2008 -r vhdl_island_direct_pub1 >ref.log 2>&1
nvc --std=2008 -r vhdl_island_direct_pub1 >def.log 2>&1
nvc --std=2008 -r --no-island-fast vhdl_island_direct_pub1 >nofast.log 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r vhdl_island_direct_pub1 >nospec.log 2>&1

grep -q 'PASS vhdl_island_direct_pub1' ref.log
diff -u ref.log def.log
diff -u ref.log nofast.log
diff -u ref.log nospec.log
