set -xe

SRC="$TESTDIR/regress/psl_assert_cov1.vhd"

mkdir -p w_off w_hier w_speca

nvc --std=2008 --work=w_off/work -a --psl "$SRC"
nvc --std=2008 --work=w_off/work -e --rtl-islands=off \
    --cover=assertion,functional --cover-file=w_off/cov.ncdb psl_assert_cov1
nvc --std=2008 --work=w_off/work -r --exit-severity=failure \
    psl_assert_cov1 2>&1 > off.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=off.xml w_off/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    --out=off.json w_off/cov.ncdb

nvc --std=2008 --work=w_hier/work -a --psl "$SRC"
NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_hier/work -e --rtl-islands=hier \
    --cover=assertion,functional --cover-file=w_hier/cov.ncdb psl_assert_cov1 \
    2>&1 > elab.log
grep -q 'VHDL_ISLAND_ELAB: .*\.PSL_ASSERT_COV1\.DUT .* psl=10/10' elab.log
grep -q 'VHDL_ISLAND_ELAB: .*\.PSL_ASSERT_COV1\.IDLE_DUT .* psl=1/1' elab.log

nvc --std=2008 --work=w_hier/work -r --exit-severity=failure \
    psl_assert_cov1 2>&1 > hier.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=hier.xml w_hier/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    --out=hier.json w_hier/cov.ncdb

nvc --std=2008 --work=w_speca/work -a --psl "$SRC"
NVC_ISLAND_SPEC=1 NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_speca/work -e \
    --rtl-islands=hier --cover=assertion,functional \
    --cover-file=w_speca/cov.ncdb psl_assert_cov1 2>&1 > elab_a.log
grep -q 'VHDL_ISLAND_INFO: .*\.PSL_ASSERT_COV1\.DUT .* a_variant=yes psl=10' elab_a.log
NVC_ISLAND_SPEC_FORCE=A nvc --std=2008 --work=w_speca/work -r \
    --exit-severity=failure psl_assert_cov1 2>&1 > speca.log || true
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    --out=speca.xml w_speca/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    --out=speca.json w_speca/cov.ncdb

diff -u off.xml hier.xml
diff -u off.json hier.json
diff -u off.xml speca.xml
diff -u off.json speca.json

# Verify exact PSL assertion and functional coverage counts in exported XML
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_OV" kind="assert" language="psl" .* attempts="8" passes="3" vacuous="3" failures="2" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_NOV" kind="assert" language="psl" .* attempts="8" passes="3" vacuous="3" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_IMPL" kind="assert" language="psl" .* attempts="8" passes="3" vacuous="4" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_NEVER_B" kind="assert" language="psl" .* attempts="8" passes="7" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_NEVER_SEQ" kind="assert" language="psl" .* attempts="8" passes="5" vacuous="0" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_ASSUME" kind="assume" language="psl" .* attempts="8" passes="1" vacuous="6" failures="1" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_BARE" kind="assert" language="psl" .* attempts="1" passes="1" vacuous="0" failures="0" disabled="0" covered="1"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_ALWAYS_OK" kind="assert" language="psl" .* attempts="8" passes="8" vacuous="0" failures="0" disabled="0" covered="1"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.DUT\.P_VAC_ONLY" kind="assert" language="psl" .* attempts="8" passes="0" vacuous="8" failures="0" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.IDLE_DUT\.P_ZERO" kind="assert" language="psl" .* attempts="0" passes="0" vacuous="0" failures="0" disabled="0" covered="0"' hier.xml
grep -q '<assertion hier="WORK\.PSL_ASSERT_COV1\.P_FALLBACK" kind="assert" language="psl" .* attempts="8" passes="3" vacuous="3" failures="2" disabled="0" covered="0"' hier.xml
grep -q '<functional hier="WORK\.PSL_ASSERT_COV1\.DUT\.C_HIT" data="3"' hier.xml
