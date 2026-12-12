set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_weak_strength.vhd \
      $TESTDIR/regress/mixed_weak_strength.sv \
      -e $eng mixed_weak_strength -r 2>&1 | tee out
  grep -q "SV_PASSED" out
  grep -q "VHDL_CHILD_PASSED" out
  grep -q "PASSED" out
  if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
done
