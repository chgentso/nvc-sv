set -xe

# Sliced / sub-offset VHDL direct-wire forwarding:
# - Split source nexus (bus12 -> hi7 + lo5 + full, wide96 -> whi48 + wlo48 + full)
# - Multi-slice drivers into wider target (pair_s(0/1), vec34(16:0)/(33:17))
# - Partial-gap fallback (gap_s(0) island + gap_s(1) behavioral process)
# - force/release on sliced port and sub-slice of shared target
# - 9-value std_logic (U/X/Z/H/L/-/W) across Mode A / Mode B
# - Exact output and --wave FST parity across all island modes

nvc --std=2008 -a "$TESTDIR/regress/vhdl_island_direct_slice1.vhd"
nvc --std=2008 -e vhdl_island_direct_slice1

NVC_RTL_ISLANDS=off nvc --std=2008 -r --wave=ref.fst vhdl_island_direct_slice1 >ref.log 2>&1
NVC_ISLAND_DIRECT_SLICE=0 nvc --std=2008 -r vhdl_island_direct_slice1 >noslice.log 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r vhdl_island_direct_slice1 >nospec.log 2>&1
NVC_ISLAND_SPEC=1 NVC_ISLAND_SPEC_START=0 nvc --std=2008 -r vhdl_island_direct_slice1 >spec.log 2>&1
nvc --std=2008 -r --no-island-fast vhdl_island_direct_slice1 >nofast.log 2>&1
nvc --std=2008 -r --wave=def.fst vhdl_island_direct_slice1 >def_wave.log 2>&1

grep -q 'PASS vhdl_island_direct_slice1' ref.log
diff -u ref.log noslice.log
diff -u ref.log nospec.log
diff -u ref.log spec.log
diff -u ref.log nofast.log
diff -u ref.log def_wave.log

fstdump ref.fst >ref.dump
fstdump def.fst >def.dump
diff -u ref.dump def.dump

# Confirm sliced direct wires are actually formed when enabled (non-wave run)
NVC_ISLAND_WIRE_STATS=1 NVC_ISLAND_DIRECT_SLICE=0 \
    nvc --std=2008 -r vhdl_island_direct_slice1 >ws_off.log 2>&1
NVC_ISLAND_WIRE_STATS=1 NVC_ISLAND_DIRECT_SLICE=1 \
    nvc --std=2008 -r vhdl_island_direct_slice1 >ws_on.log 2>&1

grep -q 'ISLAND_WIRE: src-sliced' ws_off.log
# bus12, wide96, and pair_s/vec34 become DIRECT when sliced direct wires are on
! grep -q 'ISLAND_WIRE: src-sliced' ws_on.log
grep -q 'ISLAND_WIRE: DIRECT' ws_on.log
