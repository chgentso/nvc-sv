set -xe

# Edge forwarding turned off by a force of a quiet copy in the middle of
# the run (svsim_fwdoff1.sv, svsim_edge_fwd_off): the output equals that
# of --rtl-islands=off and that with every copy run as a cone
# (NVC_SVSIM_FWD=0)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_FWD

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_fwdoff1.sv \
    -e --rtl-islands=off svsim_fwdoff1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_fwdoff1.sv -e --sv-engine=fast \
    svsim_fwdoff1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_fwdoff1 2>&1 | nodebug > f.raw
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_FWD=0 nvc --work=wf -r svsim_fwdoff1 2>&1 \
    | nodebug > n.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' n.raw > n.txt
diff -u $TESTDIR/regress/gold/svsim_fwdoff1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

# Copies were quiet, then edge forwarding went off
grep -q '^SVSIM-RT: .* quiet=[1-9][0-9]* (off) ' f.raw
