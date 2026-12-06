set -xe

# Unpacked structs (with 2-state/4-state narrow & wide vectors, enums, packed
# structs, real/shortreal, nested structs, inline fixed arrays, and skipped
# dynamic members) and unpacked unions (tagged and untagged) dump identically
# in all three SV engines and in VCD.

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_struct1.sv

for e in "k --rtl-islands=off" "i --sv-engine=islands" "f --sv-engine=fast"; do
  set -- $e
  nvc -e $2 wave_vlog_struct1 -r --wave=$1.fst > $1.out 2>&1
  if grep -q 'unpacked structures and unions are not dumped' $1.out; then
    exit 1
  fi
  fstdump $1.fst | sort > $1.dump
done

diff -u k.dump i.dump
diff -u k.dump f.dump

# Check scalar, narrow & wide 2-state/4-state, X/Z, enum, packed struct, real,
# nested struct, inline array, and member after skipped queue
grep -q '^#0 wave_vlog_struct1\.s\.b1 1$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.b8\[7:0\] 01011010$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.b8\[7:0\] 10100101$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.wide2\[71:0\] 000100100011010001010110011110001001101010111100110111101111000000010010$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.wide2\[71:0\] 111111101101110010111010100110000111011001010100001100100001000011111111$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.l8\[7:0\] 10xz0101$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.l8\[7:0\] xxxxzzzz$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.wide4\[79:0\] 11011110101011010000000100100011010001010110011110001001101010111100110111101111$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.wide4\[79:0\] zzzzzzzzxxxxxxxx1111111111111111000000000000000010101010101010100101010101010101$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.st\[1:0\] 00$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.st\[1:0\] 01$' k.dump
grep -q '^#10000000 wave_vlog_struct1\.s\.st\[1:0\] 10$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.ps 10100101$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.r 1\.5$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.r 3\.25$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.sr 2\.25$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.sub\.y\[3:0\] 0011$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.sub\.y\[3:0\] 1001$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.arr\.arr\[0\]\[7:0\] 00010001$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.arr\.arr\[1\]\[7:0\] 00100010$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.arr\.arr\[1\]\[7:0\] 00110011$' k.dump
grep -q '^#0 wave_vlog_struct1\.s\.after_q\[7:0\] 11001100$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.s\.after_q\[7:0\] 11011101$' k.dump

# Queue member is skipped cleanly
if grep -q '\.s\.q' k.dump; then exit 1; fi

# Tagged union & untagged union
grep -q '^#0 wave_vlog_struct1\.tu\.\$tag 00000000000000000000000000000000$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.tu\.\$tag 00000000000000000000000000000001$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.tu\.Val 00000000000000000000000001111011$' k.dump
grep -q '^#10000000 wave_vlog_struct1\.tu\.\$tag 00000000000000000000000000000010$' k.dump
grep -q '^#10000000 wave_vlog_struct1\.tu\.Flt 6\.75$' k.dump
grep -q '^#0 wave_vlog_struct1\.uu\.sub\.x 00000000000000000000000000000111$' k.dump
grep -q '^#0 wave_vlog_struct1\.uu\.sub\.y\[3:0\] 0101$' k.dump
grep -q '^#5000000 wave_vlog_struct1\.uu\.r 4\.5$' k.dump

# Check FST/VCD scope types
nvc -e --rtl-islands=off wave_vlog_struct1 -r --wave=v.vcd --format=vcd
grep -q '^\$scope struct s \$end' v.vcd
grep -q '^\$scope struct sub \$end' v.vcd
grep -q '^\$scope sv_array arr \$end' v.vcd
grep -q '^\$scope union tu \$end' v.vcd
grep -q '^\$scope union uu \$end' v.vcd
