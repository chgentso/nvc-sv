set -xe

SRC="$TESTDIR/regress/vhdl_assert_cov1.vhd"

mkdir -p w_off w_hier w_speca w_stmt_off w_stmt_hier

# 1. --cover=assertion across off, hier (Mode B), and forced Mode A
nvc --std=2008 --work=w_off/work -a "$SRC"
nvc --std=2008 --work=w_off/work -e --rtl-islands=off \
    --cover=assertion --cover-file=w_off/cov.ncdb vhdl_assert_cov1
nvc --std=2008 --work=w_off/work -r --exit-severity=failure \
    vhdl_assert_cov1 2>&1 > off.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=off.xml w_off/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    --out=off.json w_off/cov.ncdb

nvc --std=2008 --work=w_hier/work -a "$SRC"
NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_hier/work -e --rtl-islands=hier \
    --cover=assertion --cover-file=w_hier/cov.ncdb vhdl_assert_cov1 \
    2>&1 > elab.log
grep -q 'VHDL_ISLAND_ELAB: .*\.VHDL_ASSERT_COV1\.DUT .* fused_procs=2/3' elab.log
nvc --std=2008 --work=w_hier/work -r --exit-severity=failure \
    vhdl_assert_cov1 2>&1 > hier.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=hier.xml w_hier/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    --out=hier.json w_hier/cov.ncdb

nvc --std=2008 --work=w_speca/work -a "$SRC"
NVC_ISLAND_SPEC=1 NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_speca/work -e \
    --rtl-islands=hier --cover=assertion --cover-file=w_speca/cov.ncdb \
    vhdl_assert_cov1 2>&1 > elab_a.log
grep -q 'VHDL_ISLAND_INFO: .*\.VHDL_ASSERT_COV1\.FF_DUT .* a_variant=yes' elab_a.log
NVC_ISLAND_SPEC_FORCE=A nvc --std=2008 --work=w_speca/work -r \
    --exit-severity=failure vhdl_assert_cov1 2>&1 > speca.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=speca.xml w_speca/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    --out=speca.json w_speca/cov.ncdb

diff -u off.xml hier.xml
diff -u off.json hier.json
diff -u off.xml speca.xml
diff -u off.json speca.json

# 2. Combined --cover=statement,assertion (assert and stmt item in same cscope)
nvc --std=2008 --work=w_stmt_off/work -a "$SRC"
nvc --std=2008 --work=w_stmt_off/work -e --rtl-islands=off \
    --cover=statement,assertion --cover-file=w_stmt_off/cov.ncdb vhdl_assert_cov1
nvc --std=2008 --work=w_stmt_off/work -r --exit-severity=failure \
    vhdl_assert_cov1 2>&1 > stmt_off.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=stmt_off.xml w_stmt_off/cov.ncdb

nvc --std=2008 --work=w_stmt_hier/work -a "$SRC"
nvc --std=2008 --work=w_stmt_hier/work -e --rtl-islands=hier \
    --cover=statement,assertion --cover-file=w_stmt_hier/cov.ncdb vhdl_assert_cov1
nvc --std=2008 --work=w_stmt_hier/work -r --exit-severity=failure \
    vhdl_assert_cov1 2>&1 > stmt_hier.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=stmt_hier.xml w_stmt_hier/cov.ncdb

diff -u stmt_off.xml stmt_hier.xml

# Verify exact assertion coverage attributes (including unlabelled, zero-attempt,
# constant-true, loop, concurrent, Mode A FF, and no items for pure report statements)
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.DUT\.COMB_CHK\.LBL_COMB_EQ" kind="assert" language="vhdl" .* attempts="4" passes="3" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.DUT\.COMB_CHK\..*LBL_COMB_ZERO" kind="assert" language="vhdl" .* attempts="0" passes="0" vacuous="0" failures="0" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.DUT\.FF_CHK\..*LBL_FF_EN" kind="assert" language="vhdl" .* attempts="3" passes="2" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.DUT\.FF_CHK\..*LBL_LOOP_TRUE" kind="assert" language="vhdl" .* attempts="12" passes="12" vacuous="0" failures="0" disabled="0" covered="1"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.DUT\.FF_CHK\..*" kind="assert" language="vhdl" .* attempts="12" passes="11" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.FF_DUT\.FF_ONLY\..*LBL_MODE_A" kind="assert" language="vhdl" .* attempts="3" passes="2" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.FF_DUT\.FF_ONLY\..*LBL_MODE_A_TRUE" kind="assert" language="vhdl" .* attempts="12" passes="12" vacuous="0" failures="0" disabled="0" covered="1"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.DUT\.CONC_LBL\._S0" kind="assert" language="vhdl" .* attempts="3" passes="2" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.STIM\.LBL_EXT_PASS" kind="assert" language="vhdl" .* attempts="1" passes="1" vacuous="0" failures="0" disabled="0" covered="1"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.STIM\..*LBL_EXT_ZERO" kind="assert" language="vhdl" .* attempts="0" passes="0" vacuous="0" failures="0" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.VHDL_ASSERT_COV1\.STIM\._S[0-9]*" kind="assert" language="vhdl" .* attempts="1" passes="0" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '"label": *"LBL_FF_EN"' hier.json
# Pure report statements must not emit assertion tags
! grep -q 'line="32"' hier.xml
! grep -q 'line="149"' hier.xml
