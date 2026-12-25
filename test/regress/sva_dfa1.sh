set -xe

pwd
which nvc

nvc -a $TESTDIR/regress/sva_dfa1.sv
nvc -e --cover=assertion,functional --cover-file=cov.ncdb sva_dfa1
cp cov.ncdb cov.ncdb.orig

NVC_SVA_DFA=0 nvc -r sva_dfa1 > out0.txt 2> err0.txt
nvc --cover-export --format=xml -o cov0.xml cov.ncdb

cp cov.ncdb.orig cov.ncdb
NVC_SVA_DFA=1 NVC_SVA_DFA_STATS=1 nvc -r sva_dfa1 > out1.txt 2> err1.txt
nvc --cover-export --format=xml -o cov1.xml cov.ncdb

diff -u out0.txt out1.txt
diff -u cov0.xml cov1.xml

# Verify DFA stats show layered, nonlayered, and fallback paths all exercised
grep -E '\[sva-dfa\] total=11 dfa=8 layered=[1-9][0-9]* nonlayered=[1-9][0-9]* fallback=3' err1.txt

# Verify diamond multiplicity fired 2 fails on T3
test "$(grep -c 'T3 DIAMOND FAIL' out1.txt)" = 2

# Verify unbounded multiplicity resolved multiple overlapping attempts on T4
test "$(grep -c 'T4 UNB PASS' out1.txt)" -ge 2

# Verify nested vacuity did not fire cover property on T6
if grep -q 'T6 CPROP HIT' out1.txt; then
  echo "vacuous nested implication unexpectedly hit cover property"
  exit 1
fi
