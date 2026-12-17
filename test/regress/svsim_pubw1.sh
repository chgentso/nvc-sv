set -xe

# Nets kernel always @(...) blocks wait on under --sv-engine=fast: values
# and reports equal those of --rtl-islands=off per time step

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_pubw1.sv \
    -e --rtl-islands=off svsim_pubw1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_pubw1.sv \
    -e --sv-engine=fast svsim_pubw1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_pubw1.txt off.txt
# Lines inside a time step may come in another order where IEEE 1800
# leaves the order of processes open: compared as sets
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
# The writers of s and the single-write always_comb writer of t are cones
grep -q "^SVSIM-DESC: WF.PUBW1_DUT#0 procs=4/6 .* ejected:syscall=2$" f.raw
