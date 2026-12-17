set -xe

# Variables never written after their constant initial value are read as
# constants: the blocks reading them run in svsim; values and reports
# equal those of --rtl-islands=off per time step

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_constvar1.v \
    -e --rtl-islands=off svsim_constvar1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_constvar1.v \
    -e --sv-engine=fast svsim_constvar1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_constvar1.txt off.txt
# A value may change and change back inside a time step in the kernel
# (a glitch across delta cycles), not in svsim: the last line of each time
# step is compared
laststep() { awk '$1 != t && NR > 1 { print l } { t = $1; l = $0 } END { print l }'; }
(laststep < off.txt) > ps1.tmp || true
(laststep < f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

# Every process of the body is a cone
grep -q "^SVSIM-DESC: WF.SVSIM_CONSTVAR1_TAB#0 procs=4/4 " f.raw
