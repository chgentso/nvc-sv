set -xe

# The inputs of a primitive instance do not drive the nets they are
# connected to, so an output port connected to such a net is collapsed
# onto it: svsim watches no kernel signal for those nets.  The values
# equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

src=$TESTDIR/regress/svsim_udpin1.v

nvc --work=woff -a $src -e --rtl-islands=off svsim_udpin1 -r > off.raw 2>&1
nodebug < off.raw > off.txt
grep -q 'd=1001 y=0110' off.txt

NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $src -e --sv-engine=fast svsim_udpin1 \
    -r > f.raw 2>&1
nodebug < f.raw > f.txt
diff -u off.txt f.txt

# Only the inputs d enter svsim from the kernel
grep -q '^SVSIM-RT: .* watched=4 ' f.raw
