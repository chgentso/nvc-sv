set -e

# Zero-delay scheduled puts from cbNextSimTime at time zero
# (vpi_t0sched2.sv, test/vpi/vpi_t0sched2.c): same in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS NVC_VPI_T0_SCHEDULE
export TEST_NAME=vpi_t0sched2

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e 'loading plugin' || true
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so
S=$TESTDIR/regress/vpi_t0sched2.sv

cat > expect <<'EOT'
next_t0: put clk 1 inertial 0: clk=z
0: clk changed: clk=1 o=0101 c=1100
1: q=1 n=1 clk=1 d=0 nd=1 f=0 nf=1
PASSED
EOT

i=0
for e in --rtl-islands=off --sv-engine=islands --sv-engine=fast \
         --sv-engine=core ""; do
  i=$((i + 1))
  nvc --work=w$i -a $S -e $e vpi_t0sched2
  nvc --work=w$i -r $L vpi_t0sched2 2>&1 | nodebug > out$i
  diff -u expect out$i
done

# NVC_VPI_T0_SCHEDULE=0: put runs before processes start so flop misses edge
NVC_VPI_T0_SCHEDULE=0 nvc --work=w1 -r $L vpi_t0sched2 2>&1 | nodebug > old1
grep -q '^1: q=0 n=0 clk=1 ' old1
