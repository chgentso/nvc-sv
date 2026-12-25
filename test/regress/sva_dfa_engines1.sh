set -xe

pwd
which nvc

# Run across all four simulation engines with both NVC_SVA_DFA=0 and 1
for cfg in off islands fast core; do
  mkdir -p "w_$cfg"
  nvc --work="w_$cfg/work" -a "$TESTDIR/regress/sva_dfa_engines1.sv"
  if [ "$cfg" = "off" ]; then
    nvc --work="w_$cfg/work" -e --rtl-islands=off sva_dfa_engines1
  else
    nvc --work="w_$cfg/work" -e --sv-engine="$cfg" sva_dfa_engines1
  fi

  NVC_SVA_DFA=0 nvc --work="w_$cfg/work" -r sva_dfa_engines1 \
    > "out_${cfg}_0.txt" 2> "err_${cfg}_0.txt"

  if [ "$cfg" = "core" ]; then
    NVC_SVA_DFA=1 NVC_SVA_DFA_STATS=1 NVC_SV_CORE_STATS=1 \
      nvc --work="w_$cfg/work" -r sva_dfa_engines1 \
      > "out_${cfg}_1_raw.txt" 2> "err_${cfg}_1.txt"
    grep -q 'SVCORE-RT: regions=1 ' "out_${cfg}_1_raw.txt"
    grep -v '^SVCORE-RT:' "out_${cfg}_1_raw.txt" > "out_${cfg}_1.txt"
  else
    NVC_SVA_DFA=1 NVC_SVA_DFA_STATS=1 \
      nvc --work="w_$cfg/work" -r sva_dfa_engines1 \
      > "out_${cfg}_1.txt" 2> "err_${cfg}_1.txt"
  fi

  # Verify exact stdout parity against kernel reference (off + DFA=0)
  diff -u out_off_0.txt "out_${cfg}_0.txt"
  diff -u out_off_0.txt "out_${cfg}_1.txt"

  # Verify DFA stats: 12 DFA-compiled + 1 local-var fallback = 13 total
  grep -E '\[sva-dfa\] total=13 dfa=12 layered=[1-9][0-9]* nonlayered=[1-9][0-9]* fallback=1' \
    "err_${cfg}_1.txt"
done

# Verify coverage counter parity under islands and fast (DFA=0 vs DFA=1)
for cfg in islands fast; do
  mkdir -p "wc_$cfg"
  nvc --work="wc_$cfg/work" -a "$TESTDIR/regress/sva_dfa_engines1.sv"
  nvc --work="wc_$cfg/work" -e --sv-engine="$cfg" \
    --cover=assertion,functional --cover-file="cov_${cfg}.ncdb" sva_dfa_engines1
  cp "cov_${cfg}.ncdb" "cov_${cfg}.ncdb.orig"

  NVC_SVA_DFA=0 nvc --work="wc_$cfg/work" -r sva_dfa_engines1 > "cout_${cfg}_0.txt"
  nvc --cover-export --format=xml -o "cov_${cfg}_0.xml" "cov_${cfg}.ncdb"

  cp "cov_${cfg}.ncdb.orig" "cov_${cfg}.ncdb"
  NVC_SVA_DFA=1 nvc --work="wc_$cfg/work" -r sva_dfa_engines1 > "cout_${cfg}_1.txt"
  nvc --cover-export --format=xml -o "cov_${cfg}_1.xml" "cov_${cfg}.ncdb"

  diff -u out_off_0.txt "cout_${cfg}_0.txt"
  diff -u out_off_0.txt "cout_${cfg}_1.txt"
  diff -u "cov_${cfg}_0.xml" "cov_${cfg}_1.xml"
done

# Sanity check that key events actually fired
grep -q 'BASIC PASS' out_off_0.txt
grep -q 'BASIC FAIL' out_off_0.txt
grep -q 'DIAMOND FAIL' out_off_0.txt
grep -q 'CPROP HIT' out_off_0.txt
grep -q 'CSEQ HIT' out_off_0.txt
grep -q 'UNB PASS' out_off_0.txt
grep -q 'LV PASS' out_off_0.txt
[ "$(grep -c '^T23 OVL_COV HIT$' out_off_0.txt)" -eq 3 ]
[ "$(grep -c '^T25 OVL_COV HIT$' out_off_0.txt)" -eq 1 ]
[ "$(grep -c '^T24 OVL_RANGE PASS$' out_off_0.txt)" -eq 3 ]
[ "$(grep -c '^T28 OVL_RANGE FAIL$' out_off_0.txt)" -eq 3 ]
grep -q 'FINAL q=1 ovl_cov=5 ovl_pass=18 ovl_fail=7' out_off_0.txt
