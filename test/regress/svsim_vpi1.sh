set -xe

# VPI applications with --sv-engine=fast: the whole design used to fall
# back to the RTL islands with a plug-in; svsim now runs and these VPI
# tests pass under it:
#   vpi3         get/put formats, force and release of nets: a net a VPI
#                application releases takes the value of its continuous
#                assignment at once
#   vpi_island2  late value-change callback; a forced value reads back at
#                once; release of a net an always_comb block writes
#   vpi_island4  deposits from the start-of-simulation callback (clk z->1)
#                are no edge at 0+0: the flip-flops keep their initial values
#                (made at once, NVC_VPI_T0_SCHEDULE=0: vpi_t0sched1 has the
#                default order)
#   vpi_island5  force and release of unconnected outputs
#   vpi_island_cb1  value-change callbacks registered at the start of the
#                simulation see the first value of always_comb outputs at
#                time zero (output equal to the gold file)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS
export NVC_SVSIM_STRICT=1 NVC_SVSIM_STATS=1

for t in vpi3 vpi_island2 vpi_island4 vpi_island5 vpi_island_cb1; do
  nvc --work=w_$t -a $TESTDIR/regress/$t.sv -e --sv-engine=fast $t
  t0=${NVC_VPI_T0_SCHEDULE:-1}; [ $t = vpi_island4 ] && t0=0
  NVC_VPI_T0_SCHEDULE=$t0 TEST_NAME=$t \
    nvc --work=w_$t -r --load=$NVC_PLUGIN_PATH/vpi_test.so $t \
    > $t.log 2>&1 || { cat $t.log; exit 1; }
  grep -q '^SVSIM: .* svsim (' $t.log
  grep -q 'PASSED' $t.log
  ! grep -q 'FAILED' $t.log
  # Every line of a gold file in the output
  if [ -f $TESTDIR/regress/gold/$t.txt ]; then
    grep -v -e '^SVSIM' -e 'loading plugin' -e '^\*\* Debug:' $t.log \
      | diff -u $TESTDIR/regress/gold/$t.txt - > $t.diff || true
    if grep '^-[^-]' $t.diff; then exit 1; fi
  fi
done
