set -xe

# A register assigned twice per time step by a flip-flop and read by a
# kernel process under --sv-engine=fast: same output as --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_nbaglitch1.sv \
    -e --rtl-islands=off svsim_nbaglitch1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_STRICT=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_nbaglitch1.sv \
    -e --sv-engine=fast svsim_nbaglitch1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_nbaglitch1.txt off.txt
diff -u off.txt f.txt
# The flip-flop stays in the kernel with its reader
grep -q "^SVSIM-DESC: WF.SVSIM_NBAGLITCH1_DUT#0 .* glitch=1" f.raw
