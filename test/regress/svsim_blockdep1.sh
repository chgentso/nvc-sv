set -xe

# Blocking writes right after @(posedge clk) through direct ports and
# continuous assignments do not reach svsim flip-flops until the next
# delta, matching --rtl-islands=off, while combinational outputs still
# settle in the same time step.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_ARM

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_blockdep1.sv \
    -e --rtl-islands=off svsim_blockdep1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_blockdep1.sv \
    -e --sv-engine=fast svsim_blockdep1 -r 2>&1 | nodebug > f.raw
NVC_SVSIM_ARM=0 nvc --work=wf -r svsim_blockdep1 2>&1 | nodebug > noarm.txt

grep -q '^SVSIM: WF.BD_DUT#0 svsim (' f.raw
grep -v '^SVSIM' f.raw > f.txt
grep -q 'qd=11' off.txt
grep -q 'qd=22' off.txt
diff -u off.txt f.txt
diff -u off.txt noarm.txt
