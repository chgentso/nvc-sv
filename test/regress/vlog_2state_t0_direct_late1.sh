set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' -e '^CORE' || true
}

# Reference: islands off
nvc --work=w_ref -a $TESTDIR/regress/vlog_2state_t0_direct_late1.sv \
    -e --rtl-islands=off --2state=all vlog_2state_t0_direct_late1 \
    -r --wave=ref.vcd --format=vcd 2>&1 | nodebug > ref.txt
grep -q '^PASS$' ref.txt

# Default islands (both with full wave and with only the direct-linked net)
nvc --work=w_def -a $TESTDIR/regress/vlog_2state_t0_direct_late1.sv \
    -e --2state=all vlog_2state_t0_direct_late1 \
    -r --wave=def.vcd --format=vcd 2>&1 | nodebug > def.txt
diff -u ref.txt def.txt

nvc --work=w_def -r vlog_2state_t0_direct_late1 \
    --wave=mid.vcd --format=vcd \
    --include=':vlog_2state_t0_direct_late1:u_parent:mid' 2>&1 | nodebug > mid.txt
diff -u ref.txt mid.txt

# Fast engine
nvc --work=w_fast -a $TESTDIR/regress/vlog_2state_t0_direct_late1.sv \
    -e --sv-engine=fast --2state=all vlog_2state_t0_direct_late1 -r 2>&1 \
    | nodebug > fast.txt
diff -u ref.txt fast.txt

# Core engine
nvc --work=w_core -a $TESTDIR/regress/vlog_2state_t0_direct_late1.sv \
    -e --sv-engine=core --2state=all vlog_2state_t0_direct_late1 -r 2>&1 \
    | nodebug > core.txt
diff -u ref.txt core.txt
