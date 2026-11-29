set -xe

# Processes of generate scopes run as cones of --sv-engine=fast: values
# and reports equal those of --rtl-islands=off per time step

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_gen1.sv \
    -e --rtl-islands=off svsim_gen1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_gen1.sv \
    -e --sv-engine=fast svsim_gen1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_gen1.txt off.txt
# Lines inside a time step may come in another order where IEEE 1800
# leaves the order of processes open: compared as sets
diff -u <(LC_ALL=C sort off.txt) <(LC_ALL=C sort f.txt)
grep -q "^SVSIM-DESC: WF.G1_ARB#0 procs=75/75 " f.raw
