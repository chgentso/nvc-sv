set -xe

# A hierarchical reference of the test bench to quiet copies in the middle
# of the run (svsim_fwdobs1.sv, svsim_fwdq_unquiet): the output equals that
# of --rtl-islands=off and that with every copy run as a cone
# (NVC_SVSIM_FWD=0)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_FWD

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_fwdobs1.sv \
    -e --rtl-islands=off svsim_fwdobs1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_fwdobs1.sv -e --sv-engine=fast \
    svsim_fwdobs1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_fwdobs1 2>&1 | nodebug > f.raw
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_FWD=0 nvc --work=wf -r svsim_fwdobs1 2>&1 \
    | nodebug > n.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' n.raw > n.txt
diff -u $TESTDIR/regress/gold/svsim_fwdobs1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

# Edge forwarding stayed on for the copies nothing reads
grep -q '^SVSIM-RT: .* quiet=[1-9][0-9]* memrel=' f.raw
