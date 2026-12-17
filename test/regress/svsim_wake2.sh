set -xe

# Combinational processes of two bodies that wake each other through a
# handshake under --sv-engine=fast: values and reports equal those of
# --rtl-islands=off per time step

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_HOLD

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_wake2.sv \
    -e --rtl-islands=off svsim_wake2 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_wake2.sv \
    -e --sv-engine=fast svsim_wake2 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_wake2.txt off.txt
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
# Both combinational blocks are cones
grep -q "^SVSIM-DESC: WF.WAKE2_SRC#0 procs=2/2 .*comb=1" f.raw
grep -q "^SVSIM-DESC: WF.WAKE2_SNK#0 procs=3/3 .*comb=1" f.raw
