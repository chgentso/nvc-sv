set -xe

# Marks through the mark tables of --sv-engine=fast (svsim_mark1.sv): the
# output equals that of --rtl-islands=off, also once a net is forced

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_RUN

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_mark1.sv \
    -e --rtl-islands=off svsim_mark1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_mark1.sv -e --sv-engine=fast svsim_mark1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_mark1 2>&1 | nodebug > f.raw
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_RUN=0 nvc --work=wf -r svsim_mark1 2>&1 \
    | nodebug > n.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' n.raw > n.txt
diff -u $TESTDIR/regress/gold/svsim_mark1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

