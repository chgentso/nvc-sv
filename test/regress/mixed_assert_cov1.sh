set -xe

VHD="$TESTDIR/regress/mixed_assert_cov1.vhd"
SV="$TESTDIR/regress/mixed_assert_cov1.sv"

mkdir -p w_off_af w_def_af w_off_all w_def_all w_run2

# 1. --cover=assertion,functional: --rtl-islands=off vs default
nvc --std=2008 --work=w_off_af/work -a --psl "$VHD" "$SV"
nvc --std=2008 --work=w_off_af/work -e --rtl-islands=off \
    --cover=assertion,functional --cover-file=w_off_af/cov.ncdb mixed_assert_cov1
nvc --std=2008 --work=w_off_af/work -r --exit-severity=failure \
    mixed_assert_cov1 > off_af.log 2>&1
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    -o off_af.xml w_off_af/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    -o off_af.json w_off_af/cov.ncdb

nvc --std=2008 --work=w_def_af/work -a --psl "$VHD" "$SV"
nvc --std=2008 --work=w_def_af/work -e \
    --cover=assertion,functional --cover-file=w_def_af/cov.ncdb mixed_assert_cov1
nvc --std=2008 --work=w_def_af/work -r --exit-severity=failure \
    mixed_assert_cov1 > def_af.log 2>&1
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    -o def_af.xml w_def_af/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    -o def_af.json w_def_af/cov.ncdb

diff -u off_af.xml def_af.xml
diff -u off_af.json def_af.json

# 2. --cover=all: --rtl-islands=off vs default
nvc --std=2008 --work=w_off_all/work -a --psl "$VHD" "$SV"
nvc --std=2008 --work=w_off_all/work -e --rtl-islands=off \
    --cover=all --cover-file=w_off_all/cov.ncdb mixed_assert_cov1
nvc --std=2008 --work=w_off_all/work -r --exit-severity=failure \
    mixed_assert_cov1 > off_all.log 2>&1
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    -o off_all.xml w_off_all/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    -o off_all.json w_off_all/cov.ncdb

nvc --std=2008 --work=w_def_all/work -a --psl "$VHD" "$SV"
nvc --std=2008 --work=w_def_all/work -e \
    --cover=all --cover-file=w_def_all/cov.ncdb mixed_assert_cov1
nvc --std=2008 --work=w_def_all/work -r --exit-severity=failure \
    mixed_assert_cov1 > def_all.log 2>&1
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    -o def_all.xml w_def_all/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    -o def_all.json w_def_all/cov.ncdb

diff -u off_all.xml def_all.xml
diff -u off_all.json def_all.json

# 3. Verify VHDL, PSL, SV concurrent, and SV immediate items in JSON and XML
# VHDL sequential + concurrent + zero-attempt
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_VHDL\.FF_PROC\..*VHDL_FF_OK".*"kind":"assert","language":"vhdl".*"attempts":4,"passes":3,"vacuous":0,"failures":1,"disabled":0,"covered":false,"excluded":false,"status":"failed"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_VHDL\.FF_PROC\..*VHDL_ZERO_OK".*"kind":"assert","language":"vhdl".*"attempts":0,"passes":0,"vacuous":0,"failures":0,"disabled":0,"covered":false,"excluded":false,"status":"zero_attempt"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_VHDL\.VHDL_CONC_OK\._S0".*"kind":"assert","language":"vhdl".*"attempts":4,"passes":3,"vacuous":0,"failures":1,"disabled":0,"covered":false,"excluded":false,"status":"failed"' def_af.json

# PSL assert, assume, cover
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_VHDL\.PSL_ASSERT_REQ".*"kind":"assert","language":"psl".*"attempts":5,"passes":2,"vacuous":2,"failures":0,"disabled":0,"covered":true,"excluded":false,"status":"covered"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_VHDL\.PSL_ASSUME_OK".*"kind":"assume","language":"psl".*"attempts":5,"passes":1,"vacuous":3,"failures":1,"disabled":0,"covered":false,"excluded":false,"status":"failed"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_VHDL\.PSL_COV_HIT".*"hits":2,"atleast":1,"covered":true' def_af.json

# SV concurrent assert, assume, vacuous-only, zero-attempt, cover property
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcAssert_A".*"kind":"assert","language":"sva".*"attempts":5,"passes":2,"vacuous":2,"failures":0,"disabled":1,"covered":true,"excluded":false,"status":"covered"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcAssume_M".*"kind":"assume","language":"sva".*"attempts":5,"passes":1,"vacuous":2,"failures":1,"disabled":1,"covered":false,"excluded":false,"status":"failed"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcVac_A".*"kind":"assert","language":"sva".*"attempts":5,"passes":0,"vacuous":4,"failures":0,"disabled":1,"covered":false,"excluded":false,"status":"vacuous_only"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcZero_A".*"kind":"assert","language":"sva".*"attempts":0,"passes":0,"vacuous":0,"failures":0,"disabled":0,"covered":false,"excluded":false,"status":"zero_attempt"' def_af.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcCov_C".*"hits":1,"atleast":1,"covered":true' def_af.json

# SV immediate assert and cover
grep -q '"label":"SvImmAssert_A","kind":"assert","language":"sv-immediate".*"attempts":4,"passes":3,"vacuous":0,"failures":1,"disabled":0,"covered":false,"excluded":false,"status":"failed"' def_af.json
grep -q '"label":"SvImmCov_C".*"hits":1,"atleast":1,"covered":true' def_af.json

# XML checks across all languages and --cover=all
grep -q '<assertion .*language="vhdl"' def_af.xml
grep -q '<assertion .*language="psl"' def_af.xml
grep -q '<assertion .*language="sva"' def_af.xml
grep -q '<assertion .*language="sv-immediate"' def_af.xml
grep -q '<functional hier="WORK\.MIXED_ASSERT_COV1\.U_VHDL\.PSL_COV_HIT" data="2"' def_af.xml
grep -q '<functional hier="WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcCov_C" data="1"' def_af.xml
grep -q '<assertion .*language="sva"' def_all.xml
grep -q '<statement ' def_all.xml

# 4. Merge second run (G_RUN=1 covers SvConcVac_A)
nvc --std=2008 --work=w_run2/work -a --psl "$VHD" "$SV"
nvc --std=2008 --work=w_run2/work -e -gG_RUN=1 \
    --cover=assertion,functional --cover-file=w_run2/cov.ncdb mixed_assert_cov1
nvc --std=2008 --work=w_run2/work -r --exit-severity=failure \
    mixed_assert_cov1 > run2.log 2>&1

nvc --cover-merge -o merged.ncdb w_def_af/cov.ncdb w_run2/cov.ncdb
nvc --cover-export --format=json --relative="$TESTDIR/regress" \
    -o merged.json merged.ncdb
nvc --cover-export --format=xml --relative="$TESTDIR/regress" \
    -o merged.xml merged.ncdb

grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcVac_A".*"attempts":6,"passes":1,"vacuous":4,"failures":0,"disabled":1,"covered":true,"excluded":false,"status":"covered"' merged.json
grep -q '"hier":"WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcAssert_A".*"attempts":6,"passes":2,"vacuous":3,"failures":0,"disabled":1,"covered":true' merged.json
grep -q '<assertion hier="WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcVac_A" .* attempts="6" passes="1" vacuous="4" failures="0" disabled="1" covered="1"' merged.xml

# 5. HTML report (Assertions tab) and exclude file
nvc --cover-report -o html_plain merged.ncdb > report_plain.log 2>&1
test -f html_plain/index.html
grep -q '>Assertion<' html_plain/index.html
grep -qr "selectCoverage(event, 'Assertions')" html_plain/hier/
grep -qr 'id="Assertions"' html_plain/hier/
grep -qr 'assert-covered' html_plain/hier/
grep -qr 'assert-failed' html_plain/hier/
grep -qr '>Zero attempts<' html_plain/hier/

cat > excl.txt << 'EOF'
exclude WORK.MIXED_ASSERT_COV1.U_SV.SvConcZero_A
exclude WORK.MIXED_ASSERT_COV1.U_SV.SvConcAssume_M.BIN_FAILURES
exclude WORK.MIXED_ASSERT_COV1.U_VHDL.FF_PROC.*VHDL_ZERO_OK
EOF

nvc --cover-report -o html_excl --exclude-file=excl.txt merged.ncdb > report_excl.log 2>&1
grep -q "excluding assertion: 'WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcZero_A'" report_excl.log
grep -q "excluding assertion: 'WORK\.MIXED_ASSERT_COV1\.U_SV\.SvConcAssume_M\.BIN_FAILURES'" report_excl.log
grep -q "excluding assertion: 'WORK\.MIXED_ASSERT_COV1\.U_VHDL\.FF_PROC\..*VHDL_ZERO_OK'" report_excl.log
grep -qr '>Excluded<' html_excl/hier/
! grep -qr '>Zero attempts<' html_excl/hier/
