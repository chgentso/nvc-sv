set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=woff -a $TESTDIR/regress/svcore_icg_fold1.sv \
    -e --rtl-islands=off svcore_icg_fold1 \
    -r > off.raw 2>&1
nvc --work=wc4 -a $TESTDIR/regress/svcore_icg_fold1.sv \
    -e --sv-engine=core svcore_icg_fold1 \
    -r --stats > c4.raw 2>&1
nvc --work=wc2 -a $TESTDIR/regress/svcore_icg_fold1.sv \
    -e --sv-engine=core --2state=all svcore_icg_fold1 \
    -r --stats > c2.raw 2>&1

grep -q '^SVCORE-RT: regions=' c4.raw
grep -q '^SVCORE-RT: regions=' c2.raw
grep '^K[0-9]' off.raw > off.out
grep '^K[0-9]' c4.raw  > c4.out
grep '^K[0-9]' c2.raw  > c2.out
test -s off.out
diff -u off.out c4.out
diff -u off.out c2.out
