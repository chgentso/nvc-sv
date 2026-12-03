set -xe

SV=$TESTDIR/regress/sva_cov_fast1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e '/^\*\* Note: setup:/d' \
      -e '/^SVSIM-RT: /d' \
      -e '/^ISLAND_STATS:/d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

mkdir -p off isl fast
(cd off && nvc --work=work -a "$SV" -e --rtl-islands=off --cover=assertion,functional sva_cov_fast1 \
       && nvc --work=work -r --exit-severity=failure sva_cov_fast1 > raw.txt 2>&1 \
       && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../off.json sva_cov_fast1.ncdb \
       && nvc --cover-export --format=xml --relative=$TESTDIR/regress -o ../off.xml sva_cov_fast1.ncdb)
strip_noise off/raw.txt off.txt

# Islands mode keeps C-cones & report processes active under --cover=assertion,functional
(cd isl && NVC_ISLAND_STATS=1 nvc --work=work -a "$SV" -e --sv-engine=islands --cover=assertion,functional sva_cov_fast1 \
       && NVC_ISLAND_STATS=1 nvc --work=work -r --exit-severity=failure sva_cov_fast1 > raw.txt 2>&1 \
       && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../isl.json sva_cov_fast1.ncdb \
       && nvc --cover-export --format=xml --relative=$TESTDIR/regress -o ../isl.xml sva_cov_fast1.ncdb)
strip_noise isl/raw.txt isl.txt
grep -q "ISLAND_STATS:" isl/raw.txt
diff -u off.txt isl.txt
diff -u off.json isl.json
diff -u off.xml isl.xml

# Fast mode keeps svsim C-cones, R-cones, fast-skip and parking active
(cd fast && NVC_SVSIM_STATS=1 nvc --work=work -a "$SV" -e --sv-engine=fast --cover=assertion,functional sva_cov_fast1 > elab.txt 2>&1 \
        && NVC_SVSIM_RTSTATS=1 nvc --work=work -r --exit-severity=failure sva_cov_fast1 > raw.txt 2>&1 \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../fast.json sva_cov_fast1.ncdb \
        && nvc --cover-export --format=xml --relative=$TESTDIR/regress -o ../fast.xml sva_cov_fast1.ncdb)
strip_noise fast/raw.txt fast.txt
grep -q "SVSIM-DESC: WORK.SVA_COV_FAST1_DUT#0 .*ccone=3" fast/elab.txt
grep -q "SVSIM-RT: .*ccones=5 cc_evals=" fast/raw.txt
! grep -q "cc_parked=0 " fast/raw.txt
! grep -q "cc_skips=0 " fast/raw.txt
! grep -q "reports=0 " fast/raw.txt
diff -u off.txt fast.txt
diff -u off.json fast.json
diff -u off.xml fast.xml

# Verify immediate assertions in always_ff / always_comb + parked C-cones exact counts
grep -q '"label":"FfImmAssert_A".*"attempts":17,"passes":16,"vacuous":0,"failures":1' off.json
grep -q '"label":"FfImmCov_C".*"hits":1,"atleast":1,"covered":true' off.json
grep -q '"label":"CombImmAssume_M","kind":"assume".*"failures":1' off.json
grep -q '"label":"CombImmCov_C".*"hits":1' off.json
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.DutReqAck_A".*"attempts":19,"passes":1,"vacuous":15,"failures":1,"disabled":2' off.json
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.DutKnown_M".*"kind":"assume".*"attempts":19,"passes":3,"vacuous":14,"failures":0,"disabled":2,"covered":true' off.json
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.DutHit_C".*"hits":1,"atleast":1,"covered":true' off.json
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.gen_lane\[0\].LaneGnt_A".*"attempts":19,"passes":1,"vacuous":16,"failures":0,"disabled":2' off.json
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.gen_lane\[1\].LaneGnt_A".*"attempts":19,"passes":0,"vacuous":16,"failures":1,"disabled":2' off.json

# Second run accumulates cleanly into .ncdb
(cd fast && nvc --work=work -r --exit-severity=failure sva_cov_fast1 >/dev/null 2>&1 \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../fast2.json sva_cov_fast1.ncdb)
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.DutReqAck_A".*"attempts":38,"passes":2,"vacuous":30,"failures":2,"disabled":4' fast2.json
grep -q '"label":"FfImmAssert_A".*"attempts":34,"passes":32,"vacuous":0,"failures":2' fast2.json

# NVC_CHECKER_VERIFY=1 parity check under --cover=assertion,functional
(cd fast && NVC_CHECKER_VERIFY=1 nvc --work=work -r --exit-severity=failure sva_cov_fast1 > ver.txt 2>&1 \
        && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../fast3.json sva_cov_fast1.ncdb)
strip_noise fast/ver.txt ver.txt
diff -u off.txt ver.txt
grep -q '"hier":"WORK.sva_cov_fast1.u_dut.DutReqAck_A".*"attempts":57,"passes":3,"vacuous":45,"failures":3,"disabled":6' fast3.json

# Run fallback (--no-island-fast)
mkdir -p fb
(cd fb && nvc --work=work -a "$SV" -e --sv-engine=fast --cover=assertion,functional sva_cov_fast1 \
      && nvc --work=work -r --no-island-fast --exit-severity=failure sva_cov_fast1 > raw.txt 2>&1 \
      && nvc --cover-export --format=json --relative=$TESTDIR/regress -o ../fb.json sva_cov_fast1.ncdb)
diff -u off.json fb.json
