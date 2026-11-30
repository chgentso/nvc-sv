set -xe

# An always_comb block reading its own writes settles under
# --sv-engine=fast when it is the last combinational cone (its nets were
# not snapshotted, so its own stores woke it until the delta limit)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_self1.sv \
    -e --rtl-islands=off svsim_self1 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_self1.sv \
    -e --sv-engine=fast svsim_self1 -r > f.raw 2>&1
cat off.txt f.raw
grep -q '^SVSIM: WF.SVSIM_SELF1#0 svsim (' f.raw
grep -v '^SVSIM' f.raw > f.txt
grep -q '^2 y=33$' off.txt
diff -u off.txt f.txt
