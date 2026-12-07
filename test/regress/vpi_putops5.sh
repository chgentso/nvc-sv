set -e

# Sequences of puts, forces and releases from VPI, part 5 of 5 (vpi_putrand1.sv,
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

# A force of a bit of that variable does not run the assignment; a
# released bit takes the value the assignment gave it, not the value put
# before the force, and the assignment does not run again after the
# release: a value put then stays
run comb7 "67 put cv[1] 0; 67 force cv[0] 1" "wisl wf"
grep -q '^67: cv=01$' woff.comb7
run comb8 "47 force g[0] 0; 76 put cv[0] 1; 77 force cv 01; 77 release cv[0]" "wisl wf"
grep -q '^77: cv=00$' woff.comb8
run comb9 "107 force cv[1] 0; 131 release cv[1]; 131 put cv 11" "wisl wf"
grep -q '^131: cv=11$' woff.comb9
