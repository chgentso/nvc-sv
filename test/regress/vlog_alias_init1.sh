set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=auto" "--sv-engine=fast"; do
  nvc -a $TESTDIR/regress/vlog_alias_init1.sv -e $eng vlog_alias_init1 -r 2>&1 | tee out
  grep -q "PASSED" out
  if grep -qi "FAIL\|fatal" out; then exit 1; fi
done
