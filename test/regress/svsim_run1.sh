set -xe

# Runs of combinational cones of --sv-engine=fast (svsim_run1.sv): cones of
# one chunk function at consecutive places in the level order are
# evaluated in one call, with gaps of cones that are not dirty and
# instances interleaved in the level order; the output equals that of
# --rtl-islands=off and that without runs (NVC_SVSIM_RUN=0)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_RUN

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_run1.sv \
    -e --rtl-islands=off svsim_run1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_run1.sv -e --sv-engine=fast svsim_run1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_run1 2>&1 | nodebug > f.raw
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_RUN=0 nvc --work=wf -r svsim_run1 2>&1 \
    | nodebug > n.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' n.raw > n.txt
diff -u $TESTDIR/regress/gold/svsim_run1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

grep -q '^SVSIM-RT: .* runs=[1-9]' f.raw
grep -q '^SVSIM-RT: .* runs=0 ' n.raw
