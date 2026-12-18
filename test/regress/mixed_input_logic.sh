set -xe

which nvc

for eng in "--rtl-islands=off" "--sv-engine=fast"; do
  nvc --std=2008 -a $TESTDIR/regress/mixed_input_logic.vhd \
      $TESTDIR/regress/mixed_input_logic.sv \
      -e $eng mixed_input_logic -r 2>&1 | tee out
  grep -q "SV_IN_PASSED" out
  grep -q "VHDL_X_PASSED" out
  if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
done

for eng in "--sv-engine=auto" "--sv-engine=islands" "--sv-engine=fast"; do
  nvc -a $TESTDIR/regress/mixed_input_logic.sv \
      -e $eng mixed_input_logic_pv -r 2>&1 | tee out
  grep -q "PV_PASSED" out
  if grep -qi "fail\|failure\|fatal" out; then exit 1; fi
done
