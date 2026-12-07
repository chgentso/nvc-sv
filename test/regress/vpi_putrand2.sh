set -e

# Random sequences of puts, forces and releases from VPI
# (vpi_putrand1.sv, test/vpi/vpi_putrand1.c) for a fixed set of seeds, seeds 6-10
# (VPI_PUTRAND_SEEDS overrides it; vpi_putrand1 has the others): the default engine, --sv-engine=islands
# and --sv-engine=fast give the output of --rtl-islands=off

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
nvc --work=wauto -a $S -e vpi_putrand1
nvc --work=wisl -a $S -e --sv-engine=islands vpi_putrand1
nvc --work=wf -a $S -e --sv-engine=fast vpi_putrand1

fail=0
for seed in ${VPI_PUTRAND_SEEDS:-6 7 8 9 10}; do
  export VPI_PUTRAND_SEED=$seed
  for w in woff wauto wisl wf; do
    nvc --work=$w -r $L vpi_putrand1 2>&1 | nodebug > $w.$seed.txt
  done
  grep -q PASSED woff.$seed.txt
  for w in wauto wisl wf; do
    if ! diff -u woff.$seed.txt $w.$seed.txt > $w.$seed.diff; then
      echo "seed $seed: $w differs"
      head -20 $w.$seed.diff
      fail=1
    fi
  done
done

exit $fail
