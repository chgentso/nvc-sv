set -xe

# Verify P1-P3 VHDL PSL C-cone fusion on always boolean, SERE sequences,
# prev/rose/fell/stable on unpublished internal signals, sync_abort, and
# generate-local signals: 0 ext-read wsigs/deposits on DUT, exact match vs
# --rtl-islands=off, and NVC_CHECKER_VERIFY=1 in Mode B and Mode A.

SRC="$TESTDIR/regress/vhdl_island_psl_fast1.vhd"

nvc --std=2008 --work=w_off -a --psl "$SRC"
nvc --std=2008 --work=w_off -e --rtl-islands=off vhdl_island_psl_fast1
nvc --std=2008 --work=w_off -r vhdl_island_psl_fast1 2>&1 \
    | { grep -v '^\*\* Debug' || true; } > off.log

nvc --std=2008 --work=w_hier -a --psl "$SRC"
NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_hier -e --rtl-islands=hier \
    vhdl_island_psl_fast1 2>&1 > elab.log

# All 14 PSL directives in DUT (10 direct + 4 generate) must fuse
grep -q 'VHDL_ISLAND_ELAB: W_HIER\.VHDL_ISLAND_PSL_FAST1\.DUT .* psl=14/14' elab.log

# Run with wire stats and verify zero ext-read deposits on DUT internal signals
NVC_ISLAND_WIRE_STATS=2 nvc --std=2008 --work=w_hier -r vhdl_island_psl_fast1 \
    2>&1 > hier_stats.log
{ grep -v '^ISLAND_' hier_stats.log || true; } | { grep -v '^\*\* Debug' || true; } > hier.log
diff -u off.log hier.log
! grep -q 'ISLAND_WIRE: ext-read' hier_stats.log

# Lockstep verification in Mode B and forced Mode A
NVC_CHECKER_VERIFY=1 nvc --std=2008 --work=w_hier -r vhdl_island_psl_fast1 \
    2>&1 | { grep -v '^\*\* Debug' || true; } > ver_b.log
diff -u off.log ver_b.log

NVC_ISLAND_SPEC_FORCE=A NVC_CHECKER_VERIFY=1 \
    nvc --std=2008 --work=w_hier -r vhdl_island_psl_fast1 \
    2>&1 | { grep -v '^\*\* Debug' || true; } > ver_a.log
diff -u off.log ver_a.log
