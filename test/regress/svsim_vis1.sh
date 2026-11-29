set -xe

# Hidden nets without kernel signals and dead cones (svsim_vis1.sv):
# output equal to --rtl-islands=off and to --access=full

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' -e 'Note: .*visible' || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_vis1.sv \
    -e --rtl-islands=off svsim_vis1 -r 2>&1 | nodebug > off.txt
diff -u $TESTDIR/regress/gold/svsim_vis1.txt off.txt

nvc --work=wf -a $TESTDIR/regress/svsim_vis1.sv -e --sv-engine=fast svsim_vis1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r --access=full svsim_vis1 > full.raw 2>&1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r --access=auto svsim_vis1 > auto.raw 2>&1
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_DEAD=0 nvc --work=wf -r --access=auto \
    svsim_vis1 > nodead.raw 2>&1
for f in full auto nodead; do
   nodebug < $f.raw > $f.txt
   diff -u off.txt $f.txt
done

grep -q '^SVSIM-RT: .* dead=0 hidden=0$' full.raw
grep -q '^SVSIM-RT: .* dead=[1-9][0-9]* hidden=[1-9][0-9]*$' auto.raw
grep -q '^SVSIM-RT: .* dead=0 hidden=[1-9][0-9]*$' nodead.raw

# With -e and -r in one command the design is lowered before the plan
# exists: the hidden nets keep their kernel signals, dead cones are skipped
NVC_SVSIM_RTSTATS=1 nvc --work=w1 -a $TESTDIR/regress/svsim_vis1.sv \
    -e --sv-engine=fast svsim_vis1 -r --access=auto > one.raw 2>&1
nodebug < one.raw > one.txt
diff -u off.txt one.txt
grep -q '^SVSIM-RT: .* dead=[1-9][0-9]* hidden=0$' one.raw
