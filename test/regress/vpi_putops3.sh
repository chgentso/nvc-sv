set -e

# Sequences of puts, forces and releases from VPI, part 3 of 5 (vpi_putrand1.sv,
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

# A release of a bit that is not forced changes nothing: the assignment to
# kr changes it after the put
run release2 "137 put r[2] 0; 137 release r[3]; 137 put kr[2] 0" "wisl wf"
grep -q '^137: kr=0111 r=1000 ac=0001 pr\[2\]=0011 ' woff.release2

# A force of a bit of a variable an always @* block writes but does not
# read does not run the block (it waits on g and clk): the other bit
# stays unknown
run comb1 "1 force aa[1] 1" "wisl wf"
grep -q '^1: clk=0 .* aa=1x ' woff.comb1

# A release of a packed signal gives the bits that are forced the value of
# the drivers: the others keep the value put on them
run release3 "11 force kr[0] 1; 21 put kr[2] 0; 21 release kr" "wisl wf"
grep -q '^21: kr=1000 ' woff.release3

# A value put on a variable an always_comb block writes stays until the
# block runs again, when an input changes (9.2.2.2): not at the clock edge
# at 100, which the block does not read
run comb2 "96 put ac[2] x" "wisl wf"
grep -q '^96: ac=1x11 na\[2\]=0010$' woff.comb2
! grep -q '^100: .* ac=' woff.comb2
grep -q '^105: .* ac=1110 ' woff.comb2
