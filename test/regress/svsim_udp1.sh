set -xe

# Combinational UDPs and gate primitives run in svsim with
# --sv-engine=fast as continuous assignments of the value the kernel
# process computes; a body that only instantiates others still connects
# their ports in svsim.  The values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_udp1.v \
    -e --rtl-islands=off svsim_udp1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_udp1.v \
    -e --sv-engine=fast svsim_udp1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
(nodebug < $TESTDIR/regress/gold/svsim_udp1.txt) > ps1.tmp || true
diff -u ps1.tmp off.txt
diff -u off.txt f.txt

# Every table and gate is a cone, the cells with only an instance have
# a descriptor without cones
grep -q "^SVSIM: WF.T_MUX2#0 svsim (1 cones)" f.raw
grep -q "^SVSIM: WF.T_MUX8#0 svsim (1 cones)" f.raw
grep -q "^SVSIM: WF.T_AND3#0 svsim (1 cones)" f.raw
grep -q "^SVSIM: WF.T_BUF#0 svsim (1 cones)" f.raw
grep -q "^SVSIM: WF.SVSIM_UDP1_DUT#0 svsim (8 cones)" f.raw
grep -q "^SVSIM: WF.T_LUT2#0 svsim (0 cones)" f.raw
