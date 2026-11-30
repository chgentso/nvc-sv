set -xe

# Releases of elements of net arrays under --sv-engine=fast give the
# values of --rtl-islands=off (the second release woke only one of the
# continuous assignments writing the array)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_release2.sv \
    -e --rtl-islands=off svsim_release2 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_release2.sv \
    -e --sv-engine=fast svsim_release2 -r > f.raw 2>&1
cat off.txt f.raw
grep -q '^SVSIM: WF.PIPE#0 svsim (' f.raw
grep -v '^SVSIM' f.raw > f.txt
grep -q '^1 1 1 2 2$' off.txt
grep -q '^2 9 9 c c$' off.txt
grep -q '^3 5 5 6 6$' off.txt
diff -u off.txt f.txt
