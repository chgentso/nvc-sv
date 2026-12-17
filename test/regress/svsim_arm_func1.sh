set -xe

# Armed flip-flop skipping with --sv-engine=fast: the nets read inside
# functions arm a flip-flop cone, static function variables and blocking
# temporaries hold nothing between edges, an enable that goes to x or z arms
# like any other change. Values and reports per time step equal those of
# --rtl-islands=off, with skipping on and off (NVC_SVSIM_ARM=0)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_ARM

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_arm_func1.sv \
    -e --rtl-islands=off svsim_arm_func1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=wf -a \
    $TESTDIR/regress/svsim_arm_func1.sv -e --sv-engine=fast svsim_arm_func1 \
    -r > f1.raw 2>&1
NVC_SVSIM_ARM=0 nvc --work=wf -r svsim_arm_func1 2>&1 | nodebug > f0.txt
nodebug < f1.raw > f1.txt

diff -u $TESTDIR/regress/gold/svsim_arm_func1.txt off.txt
# Lines inside a time step may come in another order where IEEE 1800
# leaves the order of processes open: compared as sets
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f1.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f0.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

grep -q "^SVSIM: WF.ARM_.*_DUT#0 svsim (" f1.raw
grep -q "^SVSIM-RT: .* skipped=[1-9]" f1.raw
