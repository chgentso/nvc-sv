set -xe

# Single-driver and floating tri0/tri1 nets are absorbed natively in svsim
# (z -> 0 / z -> 1); multi-driver tri0/tri1 nets stay exact in the kernel.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_tri_pull1.sv \
    -e --rtl-islands=off svsim_tri_pull1 -r 2>&1 | nodebug > off.txt
nvc --work=wdef -a $TESTDIR/regress/svsim_tri_pull1.sv \
    -e svsim_tri_pull1 -r 2>&1 | nodebug > def.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_tri_pull1.sv \
    -e --sv-engine=fast svsim_tri_pull1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u off.txt def.txt
diff -u off.txt f.txt

# tri_single absorbs all single-driver and floating tri0/tri1 assigns
grep -q "^SVSIM-DESC: WF\.TRI_SINGLE#0 .*assign=" f.raw
! grep -q "^SVSIM-DESC: WF\.TRI_SINGLE#0 .*ejected:" f.raw
# tri_multi keeps multi-driver tri0/tri1 in the kernel
grep -q "^SVSIM-DESC: WF\.TRI_MULTI#0 .*ejected:.*multi_driver_target=" f.raw
