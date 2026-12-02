set -xe

# Verify cold runtime exits: cover + --cover=functional counters, default &
# custom assertion failure messages (including Label trace), assume failure,
# and strong end-of-sim liveness failure match --rtl-islands=off byte-for-byte.

SRC="$TESTDIR/regress/vhdl_island_psl_fast2.vhd"

nvc --std=2008 --work=w_off -a --psl "$SRC"
nvc --std=2008 --work=w_off -e --rtl-islands=off --cover=functional \
    --cover-file=off.ncdb vhdl_island_psl_fast2
nvc --std=2008 --work=w_off -r --exit-severity=failure \
    vhdl_island_psl_fast2 2>&1 \
    | grep -v '^\*\* Debug' > off.log

nvc --std=2008 --work=w_hier -a --psl "$SRC"
NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_hier -e --rtl-islands=hier \
    --cover=functional --cover-file=hier.ncdb vhdl_island_psl_fast2 2>&1 > elab.log
grep -q 'VHDL_ISLAND_ELAB: W_HIER\.VHDL_ISLAND_PSL_FAST2\.DUT .* psl=5/5' elab.log

nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast2 2>&1 \
    | grep -v '^\*\* Debug' > hier.log

diff -u off.log hier.log

# Check expected diagnostic features were exercised
grep -q 'cov_ab_hit' hier.log
grep -q 'PSL assertion failed' hier.log
grep -q 'custom_a_implies_c_failed' hier.log
grep -q 'Label FAIL_MSG' hier.log
grep -q 'PSL assumption failed' hier.log
grep -q 'Label FAIL_ASM' hier.log
grep -q 'LIVE_FAIL' hier.log || grep -q 'eventually!' hier.log

# Compare functional coverage summary reports
nvc --cover-report -o html_off off.ncdb 2>&1 \
    | grep -v '^\*\* Debug' | sed 's/html_off/html_out/g; s/W_OFF/WORK/g' > cov_off.txt
nvc --cover-report -o html_hier hier.ncdb 2>&1 \
    | grep -v '^\*\* Debug' | sed 's/html_hier/html_out/g; s/W_HIER/WORK/g' > cov_hier.txt
diff -u cov_off.txt cov_hier.txt
grep -q 'functional:.*100\.0 *% (1/1)' cov_hier.txt

# Lockstep verification in Mode B and Mode A
NVC_CHECKER_VERIFY=1 nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast2 2>&1 | grep -v '^\*\* Debug' > ver_b.log
diff -u off.log ver_b.log

NVC_ISLAND_SPEC_FORCE=A NVC_CHECKER_VERIFY=1 \
    nvc --std=2008 --work=w_hier -r --exit-severity=failure \
    vhdl_island_psl_fast2 2>&1 | grep -v '^\*\* Debug' > ver_a.log
diff -u off.log ver_a.log
