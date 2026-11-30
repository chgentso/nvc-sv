set -xe

# An update of a register by a non-blocking assignment of a process in the
# kernel is an update event even when a later one restores the value:
# --sv-engine=fast gives the same output as --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_nba1.sv \
    -e --rtl-islands=off svsim_nba1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_STRICT=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_nba1.sv \
    -e --sv-engine=fast svsim_nba1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_nba1.txt off.txt
diff -u off.txt f.txt
# The flip-flop stays in the kernel, the always @* block is a cone
grep -q "^SVSIM-DESC: WF.SVSIM_NBA1_DUT#0 procs=1/3 .* glitch=1" f.raw
