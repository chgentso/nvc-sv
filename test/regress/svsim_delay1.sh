set -xe

# Continuous assignments with a constant delay run in svsim with
# --sv-engine=fast: the delayed values and the times they change equal
# those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_delay1.v \
    -e --rtl-islands=off svsim_delay1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_delay1.v \
    -e --sv-engine=fast svsim_delay1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_delay1.txt off.txt
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

# Every delayed assignment is a cone
grep -q "^SVSIM-DESC: WF.SVSIM_DELAY1_DUT#0 procs=8/11 cones=8 (assign=8 " f.raw
