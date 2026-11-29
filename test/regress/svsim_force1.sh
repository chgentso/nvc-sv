set -xe

# Hierarchical force of a variable an always_comb block assigns before it
# reads it (svsim_force1.sv): equal to --rtl-islands=off, with stores
# that mark (NVC_SVSIM_UNMARKED=0) or not

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_UNMARKED

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_force1.sv \
    -e --rtl-islands=off svsim_force1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=2 nvc --work=wf -a $TESTDIR/regress/svsim_force1.sv \
    -e --sv-engine=fast svsim_force1 -r 2>&1 | nodebug > f.raw
NVC_SVSIM_UNMARKED=0 nvc --work=wf -r svsim_force1 2>&1 | nodebug > f0.txt

grep -v -e '^SVSIM' -e '^  ' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_force1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt f0.txt

grep -q "^SVSIM: WF.SF_DUT#0 svsim (1 cones)" f.raw
