set -xe

# Release of forced nets svsim drives (svsim_release1.sv,
# model_svsim_release): the output equals that of --rtl-islands=off, also
# with every copy run as a cone (NVC_SVSIM_FWD=0)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_FWD

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_release1.sv \
    -e --rtl-islands=off svsim_release1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_release1.sv -e --sv-engine=fast \
    svsim_release1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_release1 2>&1 | nodebug > f.raw
NVC_SVSIM_RTSTATS=1 NVC_SVSIM_FWD=0 nvc --work=wf -r svsim_release1 2>&1 \
    | nodebug > n.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' n.raw > n.txt
diff -u $TESTDIR/regress/gold/svsim_release1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

grep -q '^SVSIM-RT: .* copies=[1-9]' f.raw
