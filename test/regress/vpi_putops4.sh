set -e

# Sequences of puts, forces and releases from VPI, part 4 of 5 (vpi_putrand1.sv,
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

# An input put on before in the same callback, or changed and changed
# back, runs the block after the put
run comb3 "66 force r[1] 1; 167 put r[2] 0; 167 put ac[0] x" "wisl wf"
grep -q '^167: kr=0101 r=1010 ac=1001 ' woff.comb3
run comb4 "77 put g[0] 0; 106 transport ac 1100 113; 117 force r[3] x; 117 force r[3] 0" "wisl wf"
grep -q '^117: ac=0010 ' woff.comb4

# A released variable keeps the forced value until the block runs again
# (10.6.2)
run comb5 "37 force ac 0101; 52 put g[0] x; 76 release ac[3]" "wisl wf"
! grep -q '^80: .* ac=' woff.comb5
grep -q '^85: .* ac=x101 ' woff.comb5

# A value put on a variable that a continuous assignment writes is
# overwritten when the assignment runs again, even with the same value
run comb6 "12 put cv 11; 14 put g[1] 0" "wisl wf"
grep -q '^14: .* cv=01 ' woff.comb6
