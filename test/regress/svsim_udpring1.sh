set -xe

# Values equal --rtl-islands=off in the default engine and --sv-engine=fast
# (see the test source)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_udpring1.v \
    -e --rtl-islands=off svsim_udpring1 -r > off.txt 2>&1
nvc --work=wd -a $TESTDIR/regress/svsim_udpring1.v -e svsim_udpring1 -r > def.txt 2>&1
nvc --work=wf -a $TESTDIR/regress/svsim_udpring1.v \
    -e --sv-engine=fast svsim_udpring1 -r > fast.txt 2>&1

grep -q '^n=' off.txt
diff off.txt def.txt
diff off.txt fast.txt
