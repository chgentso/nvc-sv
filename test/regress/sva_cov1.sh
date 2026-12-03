set -xe

SV=$TESTDIR/regress/sva_cov1.sv

# Run with all 3 engines under --cover=assertion,functional (separate -e/-r for fast)
nvc --work=work -a "$SV" -e --rtl-islands=off --cover=assertion,functional sva_cov1
nvc --work=work -r --exit-severity=failure sva_cov1 > off.txt 2>&1
grep -q "PASSED" off.txt
nvc --cover-export --format=json --relative=$TESTDIR/regress -o off.json sva_cov1.ncdb
nvc --cover-export --format=xml --relative=$TESTDIR/regress -o off.xml sva_cov1.ncdb

mkdir -p isl fast
(cd isl && nvc --work=work -a "$SV" -e --sv-engine=islands --cover=assertion,functional sva_cov1 \
        && nvc --work=work -r --exit-severity=failure sva_cov1 > run.txt 2>&1 \
        && grep -q "PASSED" run.txt \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../isl.json sva_cov1.ncdb \
        && nvc --cover-export --format=xml --relative=$TESTDIR/regress -o ../isl.xml sva_cov1.ncdb)
(cd fast && nvc --work=work -a "$SV" -e --sv-engine=fast --cover=assertion,functional sva_cov1 \
        && nvc --work=work -r --exit-severity=failure sva_cov1 > run.txt 2>&1 \
        && grep -q "PASSED" run.txt \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../fast.json sva_cov1.ncdb \
        && nvc --cover-export --format=xml --relative=$TESTDIR/regress -o ../fast.xml sva_cov1.ncdb)

diff -u off.json isl.json
diff -u off.json fast.json
diff -u off.xml isl.xml
diff -u off.xml fast.xml

# Verify exact assertion and functional item fields in JSON and XML
grep -q '"hier":"WORK.sva_cov1.ConcAssert_A".*"attempts":6,"passes":2,"vacuous":2,"failures":1,"disabled":1,"covered":false,"excluded":false,"status":"failed"' off.json
grep -q '"hier":"WORK.sva_cov1.ConcAssume_M".*"kind":"assume","language":"sva".*"attempts":7,"passes":1,"vacuous":4,"failures":1,"disabled":1.*,"status":"failed"' off.json
grep -q '"hier":"WORK.sva_cov1.ConcZero_A".*"attempts":0,"passes":0,"vacuous":0,"failures":0,"disabled":0,"covered":false,"excluded":false,"status":"zero_attempt"' off.json
grep -q '"label":"ImmAssert_A","kind":"assert","language":"sv-immediate".*"attempts":7,"passes":6,"vacuous":0,"failures":1,"disabled":0' off.json
grep -q '"label":"ImmAssume_M","kind":"assume","language":"sv-immediate".*"attempts":7,"passes":6,"vacuous":0,"failures":1,"disabled":0' off.json
grep -q '"label":"DefFinal_A","kind":"assert","language":"sv-immediate".*"attempts":2,"passes":2,"vacuous":0,"failures":0,"disabled":0,"covered":true.*,"status":"covered"' off.json
grep -q '"kind":"expect","language":"sva".*"attempts":1,"passes":1,"vacuous":0,"failures":0,"disabled":0.*,"status":"covered"' off.json
grep -q '"kind":"expect","language":"sva".*"attempts":1,"passes":0,"vacuous":1,"failures":0,"disabled":0.*,"status":"vacuous_only"' off.json
grep -q '"hier":"WORK.sva_cov1.u1.SubPass_A".*"attempts":7,"passes":1,"vacuous":5,"failures":0,"disabled":1,"covered":true' off.json
grep -q '"hier":"WORK.sva_cov1.u2.SubPass_A".*"attempts":7,"passes":0,"vacuous":5,"failures":1,"disabled":1,"covered":false' off.json
grep -q '"hier":"WORK.sva_cov1.CovProp_C".*"hits":1,"atleast":1,"covered":true' off.json
grep -q '"hier":"WORK.sva_cov1.CovSeq_C".*"hits":2,"atleast":1,"covered":true' off.json
grep -q '"label":"ImmCovPlain_C".*"hits":1,"atleast":1,"covered":true' off.json
grep -q '"label":"ImmCovAct_C".*"hits":2,"atleast":1,"covered":true' off.json
grep -q '"hier":"WORK.sva_cov1.u1.SubCov_C".*"hits":1,"atleast":1,"covered":true' off.json
grep -q '"hier":"WORK.sva_cov1.u2.SubCov_C".*"hits":0,"atleast":1,"covered":false' off.json

grep -q '<assertion ' off.xml
grep -q '<functional ' off.xml
grep -q 'label="ImmAssume_M"' off.xml

# HTML report generates successfully
nvc --cover-report -o html sva_cov1.ncdb
test -f html/index.html

# Running a second time sums counts cleanly (no double counting or lost deltas)
nvc --work=work -r --exit-severity=failure sva_cov1 >/dev/null 2>&1
nvc --cover-export --format=json --relative=$TESTDIR/regress -o twice.json sva_cov1.ncdb
grep -q '"hier":"WORK.sva_cov1.ConcAssert_A".*"attempts":12,"passes":4,"vacuous":4,"failures":2,"disabled":2' twice.json
grep -q '"hier":"WORK.sva_cov1.CovSeq_C".*"hits":4' twice.json
grep -q '"hier":"WORK.sva_cov1.u1.SubPass_A".*"attempts":14,"passes":2,"vacuous":10' twice.json

# --cover=assertion alone emits assertion items but no functional items
mkdir -p only_a only_f
(cd only_a && nvc --work=work -a "$SV" -e --cover=assertion sva_cov1 \
        && nvc --work=work -r --exit-severity=failure sva_cov1 >/dev/null 2>&1 \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../only_a.json sva_cov1.ncdb)
grep -q '"functional":null' only_a.json
grep -q '"hier":"WORK.sva_cov1.ConcAssert_A"' only_a.json

# --cover=functional alone emits functional items but no assertion items
(cd only_f && nvc --work=work -a "$SV" -e --cover=functional sva_cov1 \
        && nvc --work=work -r --exit-severity=failure sva_cov1 >/dev/null 2>&1 \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../only_f.json sva_cov1.ncdb)
grep -q '"assertion":null' only_f.json
grep -q '"hier":"WORK.sva_cov1.CovSeq_C".*"hits":2' only_f.json
