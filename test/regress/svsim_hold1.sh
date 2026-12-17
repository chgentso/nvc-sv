set -xe

# Flip-flops whose register a procedural assign holds (a global reset) or
# the testbench forces run in svsim with --sv-engine=fast; values equal
# those of --rtl-islands=off per time step, and once the holds end the
# flip-flops skip edges where none of their inputs changed

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_hold1.v \
    -e --rtl-islands=off svsim_hold1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_hold1.v \
    -e --sv-engine=fast svsim_hold1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_hold1.txt off.txt
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

# The flip-flop and the continuous assignment are cones, and the held register
# is not published to the kernel on every store
grep -q "^SVSIM-DESC: WF.SVSIM_HOLD1_FF#0 procs=2/6 .*ff=1" f.raw
grep -q "^SVSIM-DESC: WF.SVSIM_HOLD1_FF#0 .*pub=0 " f.raw
grep -q "^SVSIM-RT: ff=4 .* skipped=[1-9]" f.raw
