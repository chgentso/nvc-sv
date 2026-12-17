set -xe

# Time-zero events of nets connected to the output ports of cells the
# fast engine leaves to the kernel, as svcore_portinit1: an always @
# block of the fast engine does not run at time zero for the x a port
# process copies from a variable output port no process has written yet

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --rtl-islands=off svcore_portinit1 -r 2>&1 | nodebug | sort > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --sv-engine=fast svcore_portinit1 -r > f.raw 2>&1
nodebug < f.raw | sort > f.txt

cat > want.txt <<'EOS'
0 o2=1
1000 o5=1
1000 o7=1
1500 o3=1
2000 o9=1
2500 o1=1
2500 o6=1
500 o4=1
EOS
diff -u want.txt off.txt
diff -u off.txt f.txt

# The cells which read the nets run in the fast engine
grep -q "^SVSIM: WF.PORTINIT_LUT#0 svsim" f.raw
grep -q "^SVSIM: WF.PORTINIT_VAR#0 islands" f.raw
