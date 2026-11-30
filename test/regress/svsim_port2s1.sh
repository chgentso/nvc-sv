set -xe

# A two-state output port whose net the kernel shares with a four-state
# net of the parent gives the same values under --sv-engine=fast as with
# --rtl-islands=off (the unknown bits of the shared net stayed set)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_port2s1.sv \
    -e --rtl-islands=off svsim_port2s1 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_port2s1.sv \
    -e --sv-engine=fast svsim_port2s1 -r > f.raw 2>&1
cat off.txt f.raw
grep -q '^SVSIM: WF.SVSIM_PORT2S1#0 svsim (' f.raw
grep -q '^SVSIM: WF.SUB#0 svsim (' f.raw
grep -v '^SVSIM' f.raw > f.txt
grep -q '^1 r=1 y=0 n=0$' off.txt
grep -q '^2 r=0 y=1 n=1$' off.txt
diff -u off.txt f.txt
