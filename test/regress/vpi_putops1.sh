set -e

# Sequences of puts, forces and releases from VPI (vpi_putrand1.sv,
# test/vpi/vpi_putrand1.c with VPI_PUTRAND_OPS): --sv-engine=islands and
# --sv-engine=fast give the output of --rtl-islands=off, which follows
# IEEE 1800-2017 38.34

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS
export TEST_NAME=vpi_putrand1

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e 'loading plugin' || true
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so
S=$TESTDIR/regress/vpi_putrand1.sv

nvc --work=woff -a $S -e --rtl-islands=off vpi_putrand1
nvc --work=wisl -a $S -e --sv-engine=islands vpi_putrand1
nvc --work=wf -a $S -e --sv-engine=fast vpi_putrand1

# Run the operations $2 in each engine $3 (off and those that must match)
run() {
  for w in woff $3; do
    VPI_PUTRAND_OPS="$2" nvc --work=$w -r $L vpi_putrand1 2>&1 \
      | nodebug > $w.$1
  done
  grep -q PASSED woff.$1
  for w in $3; do
    diff -u woff.$1 $w.$1
  done
}

# Two forces in one callback: the edge of each is seen (4.5, 9.4.2)
run force2 "21 force kc[0] 1; 21 force kc[0] 0" "wisl wf"
grep -q '^21: pc\[0\]=0011 nc\[0\]=0100$' woff.force2
