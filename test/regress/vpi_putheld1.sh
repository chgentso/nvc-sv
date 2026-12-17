set -e

# A value put from VPI on a net stays until one of the drivers of the net
# changes value; then the whole net is evaluated again from its drivers
# (IEEE 1800-2017 38.34), also the bits whose driver value did not change
# and those other drivers give a value.  vpi_putrand1.sv with
# test/vpi/vpi_putrand1.c and VPI_PUTRAND_OPS; every engine gives the
# output of --rtl-islands=off.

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
nvc --work=wcore -a $S -e --sv-engine=core vpi_putrand1
nvc --work=wauto -a $S -e vpi_putrand1

# Run the operations $2 in every engine
run() {
  for w in woff wisl wf wcore wauto; do
    VPI_PUTRAND_OPS="$2" nvc --work=$w -r $L vpi_putrand1 2>&1 \
      | nodebug > $w.$1
  done
  grep -q PASSED woff.$1
  for w in wisl wf wcore wauto; do
    diff -u woff.$1 $w.$1
  done
}

# kr = r ^ {g, g}: at 25 only bit 2 of the driver changes (1100 to 1000),
# and kr takes all of it, not only the bits that changed (which gave 0000)
run one1 "22 put kr 0000"
grep -q '^22: kr=0000 ' woff.one1
grep -q '^25: clk=1 .* kr=1000 ' woff.one1

# The same with a put that matures later
run one2 "22 inertial kr 0000 23"
grep -q '^23: kr=0000 ' woff.one2
grep -q '^25: clk=1 .* kr=1000 ' woff.one2

# Two drivers of kc, one for each half: g = 01 changes neither (clk is 0),
# at 25 only the driver of kc[1:0] changes value and the bits of the other
# take the value of their driver too (was 1111)
run two1 "21 put g 01; 22 put kc 1111"
grep -q '^21: kd=01 kr=0110 g=01 ' woff.two1
grep -q '^22: kc=1111 ' woff.two1
grep -q '^25: clk=1 kc=0011 ' woff.two1

# The same after a put on one bit (was 1011)
run two2 "21 put g 01; 22 put kc[3] 1"
grep -q '^22: kc=1000 ' woff.two2
grep -q '^25: clk=1 kc=0011 ' woff.two2

# Both drivers of kd change value at 25, kd[1] to the value put on it: it
# has no edge (nd[1] and pd[1] stay), whichever driver runs first
run two3 "22 put kd 01"
grep -q '^22: kd=01 nd\[1\]=0011$' woff.two3
grep -q '^25: clk=1 kc=1111 kd=00 .* nd\[0\]=0011 nr' woff.two3
! grep -q '^25: .*d\[1\]=' woff.two3
