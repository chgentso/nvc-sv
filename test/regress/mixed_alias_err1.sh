set -x

which nvc

for eng in "--rtl-islands=off" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_alias_err1.sv $TESTDIR/regress/mixed_alias_err1.vhd \
      -e $eng mixed_alias_err1
  if nvc -r mixed_alias_err1 > out 2>&1; then exit 1; fi
  grep -q "sorry, aliasing two ports together is not supported" out
done
