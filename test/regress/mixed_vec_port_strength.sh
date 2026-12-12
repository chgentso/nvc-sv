set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_vec_port_strength.sv \
      $TESTDIR/regress/mixed_vec_port_strength.vhd \
      -e $eng mixed_vec_port_strength -r 2>&1 | tee out
  grep -q "PASSED" out
  if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
done
