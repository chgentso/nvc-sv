set -xe

# Verify Mode A -> Mode B deopt on 'X' mid-sequence preserves PSL FSM state
# masks, prev() shift registers, cover hits, and failure diagnostics with
# zero corruption across Mode B, forced Mode A, stress mode, and verify mode.

SRC="$TESTDIR/regress/vhdl_island_psl_fast3.vhd"

unset NVC_ISLAND_SPEC NVC_ISLAND_SPEC_FORCE NVC_ISLAND_SPEC_STRESS
unset NVC_CHECKER_VERIFY

nvc --std=2008 --work=w_off -a --psl "$SRC"
nvc --std=2008 --work=w_off -e --rtl-islands=off vhdl_island_psl_fast3
nvc --std=2008 --work=w_off -r --exit-severity=failure \
    vhdl_island_psl_fast3 2>&1 | grep -v '^\*\* Debug' > off.log

nvc --std=2008 --work=w_hier -a --psl "$SRC"
NVC_DUMP_ISLANDS=1 NVC_ISLAND_SPEC=1 \
    nvc --std=2008 --work=w_hier -e --rtl-islands=hier \
    vhdl_island_psl_fast3 2>&1 > elab.log
grep -q 'VHDL_ISLAND_ELAB: W_HIER\.VHDL_ISLAND_PSL_FAST3\.DUT .* psl=4/4' elab.log
grep -q 'VHDL_ISLAND_INFO: W_HIER\.VHDL_ISLAND_PSL_FAST3\.DUT .* a_variant=yes psl=4' elab.log

# Mode B
nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast3 2>&1 | grep -v '^\*\* Debug' > hier_b.log
diff -u off.log hier_b.log

# Forced Mode A with mid-sequence 'X' deopt
NVC_ISLAND_SPEC_FORCE=A nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast3 2>&1 | grep -v '^\*\* Debug' > hier_a.log
diff -u off.log hier_a.log

# Spec stress mode
NVC_ISLAND_SPEC_STRESS=1 nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast3 2>&1 | grep -v '^\*\* Debug' > hier_st.log
diff -u off.log hier_st.log

# Lockstep verification in Mode B and forced Mode A
NVC_CHECKER_VERIFY=1 nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast3 2>&1 | grep -v '^\*\* Debug' > ver_b.log
diff -u off.log ver_b.log

NVC_ISLAND_SPEC_FORCE=A NVC_CHECKER_VERIFY=1 \
    nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast3 2>&1 | grep -v '^\*\* Debug' > ver_a.log
diff -u off.log ver_a.log

grep -q 'seq_fail_across_deopt' off.log
grep -q 'cov_across_deopt' off.log
