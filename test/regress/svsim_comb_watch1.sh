set -xe

# Single-write-per-path IPROC_COMB processes (both NBA and blocking) driving
# level-watched nets are absorbed into svsim in --sv-engine=fast, while a
# multi-write combinational process stays in the kernel so transient glitches
# still wake the watcher, matching --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_comb_watch1.sv \
    -e --rtl-islands=off svsim_comb_watch1 -r 2>&1 | nodebug > off.txt
nvc --work=wdef -a $TESTDIR/regress/svsim_comb_watch1.sv \
    -e svsim_comb_watch1 -r 2>&1 | nodebug > def.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_comb_watch1.sv \
    -e --sv-engine=fast svsim_comb_watch1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u off.txt def.txt
diff -u off.txt f.txt

# Both single-write-per-path comb processes (NBA + blocking) are absorbed (procs=2/7, comb=2),
# while the multi-write blocking process and the 3 watchers stay ejected
grep -q '^SVSIM-DESC: WF\.COMB_WATCH_CELL#0 procs=2/7 cones=2 (assign=0 comb=2 ' f.raw
