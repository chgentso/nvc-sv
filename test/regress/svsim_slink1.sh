set -xe

# End-to-end verification of svsim slice-links (svsim_slink) across all three
# engines (--rtl-islands=off, --sv-engine=islands, --sv-engine=fast) and both
# --access=auto and --access=full.

unset NVC_ACCESS NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_RTSTATS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_slink1.sv \
    -e --rtl-islands=off svsim_slink1 -r > off.raw 2>&1
nodebug < off.raw > off.txt

nvc --work=wisl -a $TESTDIR/regress/svsim_slink1.sv \
    -e --sv-engine=islands svsim_slink1 -r > isl.raw 2>&1
nodebug < isl.raw > isl.txt

NVC_SVSIM_RTSTATS=1 nvc --work=wauto -a $TESTDIR/regress/svsim_slink1.sv \
    -e --sv-engine=fast svsim_slink1 -r --access=auto > auto.raw 2>&1
grep -v -e '^SVSIM-RT:' auto.raw | nodebug > auto.txt

NVC_SVSIM_RTSTATS=1 nvc --work=wfull -a $TESTDIR/regress/svsim_slink1.sv \
    -e --sv-engine=fast svsim_slink1 -r --access=full > full.raw 2>&1
grep -v -e '^SVSIM-RT:' full.raw | nodebug > full.txt

diff -u off.txt isl.txt
diff -u off.txt auto.txt
diff -u off.txt full.txt

# Verify slice-links are actively built in fast mode
grep -q 'SVSIM-RT:.*slink_dn=[1-9]' auto.raw
grep -q 'SVSIM-RT:.*slink_up=[1-9]' auto.raw
