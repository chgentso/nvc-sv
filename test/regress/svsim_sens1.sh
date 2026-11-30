set -xe

# always @(...) blocks with bit-select event expressions or events on nets
# they do not read under --sv-engine=fast: same output as --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_sens1.sv \
    -e --rtl-islands=off svsim_sens1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_STRICT=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_sens1.sv \
    -e --sv-engine=fast svsim_sens1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_sens1.txt off.txt
diff -u off.txt f.txt
# Every process of the module is a cone
grep -q "^SVSIM-DESC: WF.SVSIM_SENS1_DUT#0 procs=9/9 " f.raw
