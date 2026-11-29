set -xe

# 2-state variants of svsim cones (NVC_SVSIM_2S=1, owner's U/X rule):
# values per time step equal those of --rtl-islands=off and of the exact
# cones only (the default), and both variants run (NVC_SVSIM_STATS=1)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_2s1.sv \
    -e --rtl-islands=off svsim_2s1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_2S=1 NVC_SVSIM_STATS=2 nvc --work=wf -a $TESTDIR/regress/svsim_2s1.sv \
    -e --sv-engine=fast svsim_2s1 -r 2>&1 | nodebug > f.raw
nvc --work=wf -r svsim_2s1 2>&1 | nodebug > f0.txt

grep -v -E '^(SVSIM|  (net|cone|edge|kernel) )' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_2s1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt f0.txt

grep -q "^SVSIM: WF.S2_ALU#0 svsim (" f.raw
grep -q "^SVSIM: WF.S2_NEXT#0 svsim (" f.raw
grep -E -q '^  cone [0-9]+ comb .* fast,.* restore=' f.raw
grep -E -q '^SVSIM-RUN: .* fast=[1-9][0-9]* deopt=[1-9]' f.raw
grep -E -q '^SVSIM-RUN: .* memrow=[1-9]' f.raw
grep -E -q '^SVSIM-RUN: .* xstore=[1-9]' f.raw
