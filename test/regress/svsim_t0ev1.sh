set -xe

# A net driven to x at time zero has no event then, one driven to a known
# value has: the always blocks svsim runs wake as in --rtl-islands=off
# (values and reports equal per time step)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_t0ev1.v \
    -e --rtl-islands=off svsim_t0ev1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_t0ev1.v \
    -e --sv-engine=fast svsim_t0ev1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_t0ev1.txt off.txt
# A value may change and change back inside a time step in the kernel
# (a glitch across delta cycles), not in svsim: the last line of each time
# step is compared
laststep() { awk '$1 != t && NR > 1 { print l } { t = $1; l = $0 } END { print l }'; }
(laststep < off.txt) > ps1.tmp || true
(laststep < f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

# Both processes of the body are cones
grep -q "^SVSIM-DESC: WF.SVSIM_T0EV1_TAB#0 procs=2/2 " f.raw
