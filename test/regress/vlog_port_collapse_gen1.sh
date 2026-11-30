set -xe

# Shared-generate in-bounds slice collapsing, OOB fallback, and accurate
# multi-driver detection across --rtl-islands=off, --sv-engine=islands,
# and --sv-engine=fast.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/vlog_port_collapse_gen1.sv \
    -e --rtl-islands=off vlog_port_collapse_gen1 -r > off.raw 2>&1
nodebug < off.raw > off.txt

nvc --work=wisl -a $TESTDIR/regress/vlog_port_collapse_gen1.sv \
    -e --sv-engine=islands vlog_port_collapse_gen1 -r > isl.raw 2>&1
nodebug < isl.raw > isl.txt

nvc --work=wfast -a $TESTDIR/regress/vlog_port_collapse_gen1.sv \
    -e --sv-engine=fast vlog_port_collapse_gen1 -r > fast.raw 2>&1
nodebug < fast.raw > fast.txt

grep -q "^t1 y=10000010 q=40600020 oob_y=11001011 oob_q=d2301674 part_q=111010101100010111 io=z1z0z1z1 obs=z1z0z1z1$" off.txt
grep -q "^t2 y=01101001 q=ab89efcd$" off.txt
grep -q "^same s=1 r12=00 multi=1 inl=1 ind=1 ind2=1 wild=1 nd0=1 ov=1111 disj=fedc dj_seen=1$" off.txt
grep -q "^diff s=0 r12=11 multi=x inl=x ind=x ind2=x wild=x nd0=x ov=xxxx disj=f1d3 dj_seen=0$" off.txt
diff -u off.txt isl.txt
diff -u off.txt fast.txt
