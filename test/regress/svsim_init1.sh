set -xe

# Initial blocks that only set variables to constants run in svsim with
# --sv-engine=fast: the output equals that of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_init1.v \
    -e --rtl-islands=off svsim_init1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_init1.v \
    -e --sv-engine=fast svsim_init1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_init1.txt off.txt
diff -u off.txt f.txt

# The RAM cell and the shift register run in svsim, initial blocks too
grep -q "^SVSIM-DESC: WF.NL_RAM64Q#0 procs=8/8 cones=8 .*ff=1 " f.raw
grep -q "^SVSIM-DESC: WF.SVSIM_INIT1_SRL#0 procs=4/4 cones=4 .*ff=1 " f.raw
grep -q "^SVSIM-DESC: WF.SVSIM_INIT1_KERN#0 .*ejected:initial=2 multi_driver_target=1" f.raw
