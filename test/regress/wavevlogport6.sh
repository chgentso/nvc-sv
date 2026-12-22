set -xe

# Ports connected to slices of 3D and 4D packed arrays (including ascending
# ranges, middle-dimension part selects, and bit/part selects of slices) must
# be dumped deterministically without out-of-bounds offsets or cross-instance
# aliasing across core, fast, and kernel engines.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_WAVE_DIRECT

run() {
   name=$1; shift
   env "$@" nvc -a $TESTDIR/regress/wavevlogport6.sv -e wavevlogport6 \
      -r --wave=$name.fst 2>$name.err
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort -s -k1.2,1n -k2,2 > $name.dump
}

run core  NVC_SV_ENGINE=core
run core2 NVC_SV_ENGINE=core
run fast  NVC_SV_ENGINE=fast
run off   NVC_RTL_ISLANDS=off

diff -u core.dump core2.dump
diff -u core.dump fast.dump
diff -u core.dump off.dump

if grep -q 'not a net' fast.err; then exit 1; fi
if grep -q 'not a net' core.err; then exit 1; fi

# Check final values for each bank/slot slice (m_in=3 on last posedge: 0..3)
last() { grep -F " wavevlogport6.$1 " core.dump | tail -n 1 | cut -d' ' -f3; }
test "$(last 'bank[0].slot[0].u.dout[1:0]')" = 11
test "$(last 'bank[0].slot[1].u.dout[1:0]')" = 10
test "$(last 'bank[1].slot[0].u.dout[1:0]')" = 01
test "$(last 'bank[1].slot[1].u.dout[1:0]')" = 00
test "$(last 'bank[0].uasc.dout[1:0]')" = 11
test "$(last 'bank[1].uasc.dout[1:0]')" = 00
test "$(last 'bank[0].u4.dout[3:0]')" = 1101
test "$(last 'bank[1].u4.dout[3:0]')" = 1110
test "$(last 'bank[0].s4s.in[1:0]')" = 10
test "$(last 'bank[1].s4s.in[1:0]')" = 11
test "$(last 'bank[0].smid.in[3:0]')" = 1011
test "$(last 'bank[1].smid.in[3:0]')" = 0001
test "$(last 'bank[0].sbit.in[0:0]')" = 1
test "$(last 'bank[1].sbit.in[0:0]')" = 0
