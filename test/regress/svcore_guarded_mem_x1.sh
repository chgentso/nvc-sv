set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=woff -a $TESTDIR/regress/svcore_guarded_mem_x1.sv \
    -e --rtl-islands=off svcore_guarded_mem_x1 \
    -r > off.raw 2>&1
nvc --work=wc -a $TESTDIR/regress/svcore_guarded_mem_x1.sv \
    -e --sv-engine=core svcore_guarded_mem_x1 \
    -r --stats > core.raw 2>&1

grep -q '^SVCORE-RT: regions=' core.raw
grep '^S[0-9]' off.raw > off.out
grep '^S[0-9]' core.raw > core.out
test -s off.out
diff -u off.out core.out
