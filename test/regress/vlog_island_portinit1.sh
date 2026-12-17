set -xe

# SV island time-zero unknown-value suppression and reset-late narrowing:
# both svcore_portinit1 and vlog_island_portinit1 must match --rtl-islands=off
# across --sv-engine=islands, auto, fast and core.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e '^SVCORE' -e '^ISLAND' -e '^  ' || true
}

# 1. svcore_portinit1 under off, islands and auto
nvc --work=wp_off -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --rtl-islands=off svcore_portinit1 -r 2>&1 | nodebug | sort > p_off.txt
nvc --work=wp_isl -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --sv-engine=islands svcore_portinit1 -r 2>&1 | nodebug | sort > p_isl.txt
nvc --work=wp_auto -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --sv-engine=auto svcore_portinit1 -r 2>&1 | nodebug | sort > p_auto.txt

cat > p_want.txt <<'EOS'
0 o2=1
1000 o5=1
1000 o7=1
1500 o3=1
2000 o9=1
2500 o1=1
2500 o6=1
500 o4=1
EOS
diff -u p_want.txt p_off.txt
diff -u p_off.txt p_isl.txt
diff -u p_off.txt p_auto.txt

# 2. vlog_island_portinit1 across all five engine settings
nvc --work=wi_off -a $TESTDIR/regress/vlog_island_portinit1.sv \
    -e --rtl-islands=off vlog_island_portinit1 -r 2>&1 | nodebug | sort > i_off.txt
for eng in islands auto fast core; do
  nvc --work=wi_$eng -a $TESTDIR/regress/vlog_island_portinit1.sv \
      -e --sv-engine=$eng vlog_island_portinit1 -r 2>&1 | nodebug | sort > i_$eng.txt
  diff -u i_off.txt i_$eng.txt
done

cat > i_want.txt <<'EOS'
0 b1=1
0 oc_k=0
0 op_k=1
0 ou_k=0
0 vc_k=0
0 vm=1xxx
1000 op_x=1
1000 os_x=1
t1 op_x=x oc_x=x os_x=x ou_x=x seen=1 vx=xxxx vm=1xxx
EOS
diff -u i_want.txt i_off.txt
