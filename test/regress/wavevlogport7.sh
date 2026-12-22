set -xe

# Ports connected to members and bit/part selects of members of packed
# structures and unions (e.g. .din(s.f[7:4]), .din(s.sub.lo), .din(u.parts.b))
# must be dumped identically by core, fast, and kernel engines without a note.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_WAVE_DIRECT

run() {
   name=$1; shift
   env "$@" nvc -a $TESTDIR/regress/wavevlogport7.sv -e wavevlogport7 \
      -r --wave=$name.fst 2>$name.err
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort -s -k1.2,1n -k2,2 > $name.dump
}

run core NVC_SV_ENGINE=core
run fast NVC_SV_ENGINE=fast
run off  NVC_RTL_ISLANDS=off

diff -u core.dump fast.dump
diff -u core.dump off.dump

if grep -q 'not a net' fast.err; then exit 1; fi
if grep -q 'not a net' core.err; then exit 1; fi

last() { grep -F " wavevlogport7.$1 " fast.dump | tail -n 1 | cut -d' ' -f3; }
test "$(last 'u_all.din[7:0]')" = 01010100
test "$(last 'u_part.din[3:0]')" = 0101
test "$(last 'u_bit.din[0:0]')" = 1
test "$(last 'u_sub.din[3:0]')" = 1100
test "$(last 'u_nest.din[1:0]')" = 00
test "$(last 'u_en.din[0:0]')" = 0
test "$(last 'u_ub.din[3:0]')" = 1100
