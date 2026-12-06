set -xe

# A sequential UDP output without an initial statement starts at x: the
# kernel net it drives takes x in svsim as in the kernel engine.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_udp_xinit1.sv \
    -e --rtl-islands=off svsim_udp_xinit1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_udp_xinit1.sv \
    -e --sv-engine=fast svsim_udp_xinit1 -r 2>&1 | nodebug > f.txt

grep -q "^out=x l=x ob=0" off.txt
diff -u off.txt f.txt
