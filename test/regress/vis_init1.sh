set -xe

# The initial value of a variable reads a net that nothing else makes
# visible (vis_init1.sv): with the default --access=auto the net is not
# left out, in a run split from the elaboration too, with either engine

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

nvc --work=woff -a $TESTDIR/regress/vis_init1.sv -e --rtl-islands=off \
    vis_init1 -r 2>&1 | out > off.txt
grep -q '^q=' off.txt

for e in islands fast; do
  nvc --work=w$e -a $TESTDIR/regress/vis_init1.sv
  nvc --work=w$e -e --sv-engine=$e vis_init1
  nvc --work=w$e -r vis_init1 2>&1 | out > $e.txt
  diff -u off.txt $e.txt
  nvc --work=w$e -r --access=full vis_init1 2>&1 | out > $e.full.txt
  diff -u off.txt $e.full.txt
done
