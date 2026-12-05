set -xe

# Non-blocking assignments with a constant intra-assignment delay run in
# svsim with --sv-engine=fast: the values and the times they change equal
# those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_dnba1.v \
    -e --rtl-islands=off svsim_dnba1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_dnba1.v \
    -e --sv-engine=fast svsim_dnba1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_dnba1.txt off.txt
diff -u off.txt f.txt

# Every process of the cells runs in svsim
grep -q "^SVSIM-DESC: WF.SVSIM_DNBA1_RAM#0 procs=5/5 cones=5 .*ff=1 " f.raw
grep -q "^SVSIM-DESC: WF.SVSIM_DNBA1_SRL#0 procs=3/3 cones=3 .*ff=1 " f.raw
grep -qE 'delayed_nba=[1-9][0-9]*/[1-9]' f.raw
