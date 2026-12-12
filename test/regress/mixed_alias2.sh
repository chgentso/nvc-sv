set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=auto" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_alias2.v $TESTDIR/regress/mixed_alias2.vhd \
      -e $eng mixed_alias2
  nvc --std=2008 -r mixed_alias2 2>&1 | tee out
  grep -q "PASSED" out
  if grep -qi "failure\|fatal" out; then exit 1; fi
done
