set -xe

# A covergroup and a function read variables of the module (vis_cg1.sv):
# with the default --access=auto they keep their place in the instance,
# in a run split from the elaboration too, with either engine

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

nvc --work=woff -a $TESTDIR/regress/vis_cg1.sv -e --rtl-islands=off \
    vis_cg1 -r 2>&1 | out > off.txt
grep -q '^cov=100.0 n2=12' off.txt

for e in islands fast; do
  nvc --work=w$e -a $TESTDIR/regress/vis_cg1.sv
  nvc --work=w$e -e --sv-engine=$e vis_cg1
  nvc --work=w$e -r vis_cg1 2>&1 | out > $e.txt
  diff -u off.txt $e.txt
  nvc --work=w$e -r --access=full vis_cg1 2>&1 | out > $e.full.txt
  diff -u off.txt $e.full.txt
done
