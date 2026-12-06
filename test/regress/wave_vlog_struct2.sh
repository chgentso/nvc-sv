set -xe

# Fixed-size 1D/2D arrays of unpacked structs obey --dump-arrays, bit budgets,
# and exact --include overrides; submodule / generate-block structs dump cleanly
# in all three SV engines.

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_struct2.sv

# 1. Default --wave: generate/submodule structs dumped; arrays skipped with note
nvc -e --rtl-islands=off wave_vlog_struct2 -r --wave=def.fst > def.out 2>&1
grep -q 'not dumped to the waveform: 2 unpacked arrays' def.out
fstdump def.fst | sort > def.dump
grep -q 'wave_vlog_struct2\.gen\[0\]\.u\.local_s\.a\[7:0\] 00000001' def.dump
grep -q 'wave_vlog_struct2\.gen\[1\]\.u\.local_s\.a\[7:0\] 00000010' def.dump
if grep -q 'wave_vlog_struct2\.arr1' def.dump; then exit 1; fi
if grep -q 'wave_vlog_struct2\.arr2' def.dump; then exit 1; fi

# 2. --dump-arrays: 1D & 2D struct arrays dumped identically in all 3 engines
for e in "k --rtl-islands=off" "i --sv-engine=islands" "f --sv-engine=fast"; do
  set -- $e
  nvc -e $2 wave_vlog_struct2 -r --wave=$1.fst --dump-arrays > $1.out 2>&1
  if grep -q 'not dumped' $1.out; then exit 1; fi
  fstdump $1.fst | sort > $1.dump
done

diff -u k.dump i.dump
diff -u k.dump f.dump

grep -q '^#0 wave_vlog_struct2\.arr1\.\[0\]\.a\[7:0\] 00010000$' k.dump
grep -q '^#0 wave_vlog_struct2\.arr1\.\[1\]\.a\[7:0\] 00100000$' k.dump
grep -q '^#5000000 wave_vlog_struct2\.arr1\.\[1\]\.a\[7:0\] 00100101$' k.dump
grep -q '^#15000000 wave_vlog_struct2\.arr1\.\[2\]\.b\[3:0\] 1111$' k.dump
grep -q '^#0 wave_vlog_struct2\.arr2\.\[1\]\.\[0\]\.b\[3:0\] 0010$' k.dump
grep -q '^#5000000 wave_vlog_struct2\.arr2\.\[1\]\.\[0\]\.b\[3:0\] 1001$' k.dump
grep -q '^#5000000 wave_vlog_struct2\.gen\[0\]\.u\.local_s\.a\[7:0\] 00000010$' k.dump
grep -q '^#15000000 wave_vlog_struct2\.gen\[1\]\.u\.local_s\.a\[7:0\] 00000100$' k.dump

# 3. Exact --include overrides --dump-arrays
nvc -e --rtl-islands=off wave_vlog_struct2 -r --wave=inc.fst \
    --include=:wave_vlog_struct2:arr1 > inc.out 2>&1
fstdump inc.fst | sort > inc.dump
grep -q 'wave_vlog_struct2\.arr1\.\[1\]\.a\[7:0\] 00100101' inc.dump
if grep -q 'wave_vlog_struct2\.arr2' inc.dump; then exit 1; fi

# 4. Bit budget skips oversize struct arrays with note
nvc -e --rtl-islands=off wave_vlog_struct2 -r --wave=lim.fst \
    --dump-arrays --dump-arrays-bits=40 > lim.out 2>&1
grep -q 'over the limits of --dump-arrays' lim.out
fstdump lim.fst | sort > lim.dump
grep -q 'wave_vlog_struct2\.arr1\.\[0\]\.a\[7:0\]' lim.dump
if grep -q 'wave_vlog_struct2\.arr2' lim.dump; then exit 1; fi

# 5. VCD scope types for 1D & 2D arrays of structs
nvc -e --rtl-islands=off wave_vlog_struct2 -r --wave=v.vcd --format=vcd \
    --dump-arrays
grep -q '^\$scope sv_array arr1 \$end' v.vcd
grep -q '^\$scope sv_array arr2 \$end' v.vcd
grep -q '^\$scope struct \[0\] \$end' v.vcd
