set -xe

# uvm_hdl_* calls with constant paths (svhdl2.sv) make the signals they
# name visible: with the default --access=auto and the SV engine their
# cones still run, in a run split from the elaboration too, and the
# access report gives the reason

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

for e in islands fast; do
  nvc --work=w$e -a $TESTDIR/regress/svhdl2.sv
  nvc --work=w$e -e --sv-engine=$e svhdl2
  nvc --work=w$e -r --access-report=$e.rpt svhdl2 > $e.txt 2>&1
  grep -q '^PASSED' $e.txt
  ! grep -q 'Error' $e.txt
done

grep -i 'svhdl2.u0.hw2reg .*uvm_hdl_\* path' fast.rpt
