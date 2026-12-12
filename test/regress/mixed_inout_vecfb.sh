set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_inout_vecfb.sv \
      $TESTDIR/regress/mixed_inout_vecfb.vhd \
      -e $eng mixed_inout_vecfb_top -r 2>&1 | tee out1
  grep -q "PASSED_V1" out1
  if grep -qi "fail\|failure\|fatal" out1; then exit 1; fi

  nvc --std=2008 -e $eng mixed_inout_vecfb_vtop -r 2>&1 | tee out2
  grep -q "PASSED_V2" out2
  if grep -qi "fail\|failure\|fatal" out2; then exit 1; fi
done
