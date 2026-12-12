set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_alias3.sv $TESTDIR/regress/mixed_alias3.vhd \
      -e $eng mixed_alias3 -r 2>&1 | tee out
  grep -q "PASSED" out
  if grep -qi "failure\|fatal" out; then exit 1; fi
done
