set -xe

# Every delayed non-blocking update that changes a variable a kernel
# process waits on is an event with --sv-engine=fast, as with
# --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_dnba2.v \
    -e --rtl-islands=off svsim_dnba2 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_dnba2.v \
    -e --sv-engine=fast svsim_dnba2 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_dnba2.txt off.txt
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
grep -q "^SVSIM-DESC: WF.SVSIM_DNBA2_REG#0 procs=2/2 cones=2 .*ff=1 " f.raw
