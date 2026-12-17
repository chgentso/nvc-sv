set -xe

# Ports connected to concatenations of nets/constants or constant literals,
# as the carry cells of a netlist are connected bit by bit, are port links
# of svsim with --sv-engine=fast instead of kernel processes; an output
# concatenation with a net that has another driver stays a kernel
# connection.  The values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_link1.v \
    -e --rtl-islands=off svsim_link1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_link1.v \
    -e --sv-engine=fast svsim_link1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
(nodebug < $TESTDIR/regress/gold/svsim_link1.txt) > ps1.tmp || true
diff -u ps1.tmp off.txt
diff -u off.txt f.txt
! grep -q FAILED f.txt

# Ten connections of the body are concatenations/constants it lists for links;
# the nine without an output net that has another driver are links
grep -q "^SVSIM-DESC: WF.SVSIM_LINK1_DUT#0 .* link=10)" f.raw
grep -q "^SVSIM-RT: .* links=9" f.raw
