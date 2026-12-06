set -xe

# Delay-free sequential UDPs run natively in svsim as FF cones (0 JIT chunks)
# with per-time-step equivalence across --rtl-islands=off, default, and
# --sv-engine=fast.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_udp_seq1.sv \
    -e --rtl-islands=off svsim_udp_seq1 -r 2>&1 | nodebug > off.txt
nvc --work=wdef -a $TESTDIR/regress/svsim_udp_seq1.sv \
    -e svsim_udp_seq1 -r 2>&1 | nodebug > def.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_udp_seq1.sv \
    -e --sv-engine=fast svsim_udp_seq1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u off.txt def.txt
diff -u off.txt f.txt

# Sequential UDPs run natively in svsim with 1 FF cone and 0 JIT chunks
grep -q "^SVSIM-DESC: WF\.SEQ_DFF_AR#0 .*ff=1 .*chunks=0" f.raw
grep -q "^SVSIM-DESC: WF\.SEQ_DFF_INIT0#0 .*ff=1 .*chunks=0" f.raw
grep -q "^SVSIM-DESC: WF\.SEQ_DFF_INIT1#0 .*ff=1 .*chunks=0" f.raw
grep -q "^SVSIM-DESC: WF\.SEQ_LATCH#0 .*ff=1 .*chunks=0" f.raw
grep -q "^SVSIM-DESC: WF\.SEQ_DFF_C#0 .*ff=1 .*chunks=0" f.raw
