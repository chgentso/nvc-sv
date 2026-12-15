set -xe

# A port connected to a bit or part select of an element of an unpacked
# array of vectors or of a packed multi-dimensional array is dumped by every engine (the fast engine used to skip
# it with a note; so are multi-dimensional arrays and part selects of enumeration and packed structure
# ports), with the same variables and values.

run() {
   name=$1; shift
   env "$@" nvc -a $TESTDIR/regress/wavevlogport5.sv -e wavevlogport5 -r --wave=$name.fst \
      2>$name.err
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort > $name.dump
}

run core NVC_SV_ENGINE=core
run fast NVC_SV_ENGINE=fast
run off NVC_RTL_ISLANDS=off

diff -u core.dump fast.dump
diff -u core.dump off.dump

if grep -q 'not a net' fast.err; then exit 1; fi
for v in u0.clk u0.p u1.clk u1.p u2.clk u2.p g\\[0\\].u.clk g\\[1\\].u.clk m.u.p m.v.p u3.p u3.d u4.p u4.d u5.clk u5.p u5.d; do
   grep -q "wavevlogport5\.$v" fast.dump
done
