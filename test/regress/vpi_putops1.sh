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

# Puts that mature at the same time are made in order, each a change; an
# inertial delay removes the puts scheduled before on the object, a
# transport delay those that mature after it
run later1 "22 transport kd[0] x 28; 22 pure kd 10 28" "wisl wf"
grep -q '^28: kd=10 pd\[0\]=0100 pd\[1\]=0100 nd\[0\]=0100$' woff.later1
run later2 "11 transport kd[0] 1 18; 12 inertial kd[0] 1 19; 11 pure kd[1] 0 19; 12 transport kd[1] 1 18" "wisl wf"
grep -q '^18: kd=10 pd\[1\]=0011$' woff.later2
grep -q '^19: kd=11 pd\[0\]=0011$' woff.later2

# A put that matures on a forced bit does not change it
run later3 "187 transport kr 0101 198; 191 force kr[2] 0" "wisl wf"
grep -q '^198: kr=0001 pr\[0\]=0100$' woff.later3
