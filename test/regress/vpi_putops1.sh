set -e

# Sequences of puts, forces and releases from VPI, part 1 of 5 (vpi_putrand1.sv,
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

# A value put on a net stays until one of its drivers changes value: g
# changes but not the value of the assignments to kc; at 25 the driver of
# kc[1:0] changes and all of kc takes the value of its drivers
run hold1 "21 put kc 1011; 21 put g 01" "wisl wf"
grep -q '^21: kc=1011 ' woff.hold1
grep -q '^25: clk=1 kc=0011 ' woff.hold1
grep -q '^190: clk=0 kc=0000 ' woff.hold1

# Sibling bits forced and released, which re-runs the assignment in an
# engine, keep a value put
run hold2 "41 put kc[0] 1; 41 force kc[2] 1; 46 release kc[2]; 47 put kr 1001; 47 force kr[0] 0; 51 release kr[0]" "wisl wf"
grep -q '^41: kc=0101 pc\[0\]=0101 pc\[2\]=0101$' woff.hold2

# The island evaluates again at the clock edge: kr keeps the value put
run hold3 "7 put kr[3] 0" "wisl wf"
grep -q '^7: kr=0110 nr\[3\]=0001$' woff.hold3
! grep -q '^10: .* kr=' woff.hold3
