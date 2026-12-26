set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=auto"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_port_types1.sv \
      $TESTDIR/regress/mixed_port_types1.vhd \
      -e $eng mixed_port_types1 -r 2>&1 | tee out
  grep -q "MIXED_PORT_TYPES_PASSED" out
  if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
done
