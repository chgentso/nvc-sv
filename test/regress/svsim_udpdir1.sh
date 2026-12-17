set -xe

# The first port of a UDP instance is its output and the others are inputs:
# nets that gates drive and a UDP reads are not shared with the outside, so
# --sv-engine=fast takes the gates, and values equal --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_udpdir1.v \
    -e --rtl-islands=off svsim_udpdir1 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_udpdir1.v \
    -e --sv-engine=fast svsim_udpdir1 -r > f.raw 2>&1

grep -q '^z=0' off.txt
(grep '^z=' off.txt) > ps1.tmp || true
(grep '^z=' f.raw) > ps2.tmp || true
diff ps1.tmp ps2.tmp
grep -q '^SVSIM-DESC: WF.UDPD_LUT#0 procs=4/4 ' f.raw
! grep -q multi_driver_target f.raw
