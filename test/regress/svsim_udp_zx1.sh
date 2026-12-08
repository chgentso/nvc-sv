set -xe

# A z to x change of a sequential UDP input is no change (IEEE 1800-2017
# 29.6): the three engines agree that the output holds.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_udp_zx1.sv \
    -e --rtl-islands=off svsim_udp_zx1 -r 2>&1 | nodebug > off.txt
nvc --work=wd -a $TESTDIR/regress/svsim_udp_zx1.sv \
    -e svsim_udp_zx1 -r 2>&1 | nodebug > d.txt
nvc --work=wf -a $TESTDIR/regress/svsim_udp_zx1.sv \
    -e --sv-engine=fast svsim_udp_zx1 -r 2>&1 | nodebug > f.txt

grep -q "^17 q1=1 q2=1" off.txt
grep -q "^28 q1=x q2=x" off.txt
diff -u off.txt d.txt
diff -u off.txt f.txt
