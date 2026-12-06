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

# A value put on a net stays until the driver of a bit changes value: g
# changes but not the value of the assignment to kc
run hold1 "21 put kc 1011; 21 put g 01" "wisl wf"
grep -q '^21: kc=1011 ' woff.hold1
grep -q '^190: clk=0 kc=1000 ' woff.hold1

# Sibling bits forced and released, which re-runs the assignment in an
# engine, keep a value put
run hold2 "41 put kc[0] 1; 41 force kc[2] 1; 46 release kc[2]; 47 put kr 1001; 47 force kr[0] 0; 51 release kr[0]" "wisl wf"
grep -q '^41: kc=0101 pc\[0\]=0101 pc\[2\]=0101$' woff.hold2

# The island evaluates again at the clock edge: kr keeps the value put
run hold3 "7 put kr[3] 0" "wisl wf"
grep -q '^7: kr=0110 nr\[3\]=0001$' woff.hold3
! grep -q '^10: .* kr=' woff.hold3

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

# A released bit of a net takes the value of its assignment as it is: r
# changed in the same callback, so the assignment changes kr later
run release1 "127 force r 0100; 127 force kr 0010; 127 release kr[1]" "wisl wf"
grep -q '^127: kr=0010 r=0100 ac=0010 pr\[1\]=0011 nr\[0\]=0011 nr\[1\]=0011 ' \
     woff.release1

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
