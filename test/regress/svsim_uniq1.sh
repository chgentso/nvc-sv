set -xe

# Unique and priority checks in svsim cones: reports equal those of
# --rtl-islands=off per time step, also with the 2-state variants

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

# Report lines without the delta cycle (SV delta numbers may differ)
nodelta() {
  sed -e 's/^\(\*\* [A-Za-z]*: [0-9a-z]*\)+[0-9]*:/\1:/'
}

nvc --work=woff -a $TESTDIR/regress/svsim_uniq1.sv \
    -e --rtl-islands=off svsim_uniq1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_uniq1.sv \
    -e --sv-engine=fast svsim_uniq1 -r 2>&1 | nodebug > f.raw
NVC_SVSIM_2S=1 nvc --work=wf2 -a $TESTDIR/regress/svsim_uniq1.sv \
    -e --sv-engine=fast svsim_uniq1 -r 2>&1 | nodebug > f2.txt

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_uniq1.txt off.txt
# Lines inside a time step may come in another order where IEEE 1800
# leaves the order of processes open: compared as sets
(nodelta < off.txt | LC_ALL=C sort) > ps1.tmp || true
(nodelta < f.txt | LC_ALL=C sort) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
(nodelta < off.txt | LC_ALL=C sort) > ps1.tmp || true
(nodelta < f2.txt | LC_ALL=C sort) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
# Both processes are cones
grep -q "^SVSIM-DESC: WF.UNIQ1_DUT#0 procs=2/2 " f.raw
