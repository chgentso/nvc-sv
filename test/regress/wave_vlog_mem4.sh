set -xe

# Memories are dumped with --dump-arrays: each dimension is a scope of SV
# array type and only the elements which changed are written.  The dump is
# the same in every engine.

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_mem4.sv

for e in "k --rtl-islands=off" "i --sv-engine=islands" "f --sv-engine=fast"; do
  set -- $e
  nvc -e $2 wave_vlog_mem4 -r --wave=$1.fst --dump-arrays > $1.out 2>&1
  grep -q 'm1\[1\]=5' $1.out
  if grep -q 'not dumped' $1.out; then exit 1; fi
  fstdump -o $1.dump $1.fst
  diff -u $TESTDIR/regress/gold/wave_vlog_mem4.dump $1.dump
done

# The scopes of the memories in VCD
nvc -e --rtl-islands=off wave_vlog_mem4 -r --wave=v.vcd --format=vcd \
    --dump-arrays
grep -q '^\$scope sv_array m2 \$end' v.vcd
grep -q '^\$scope sv_array \[1\] \$end' v.vcd
grep -q '^\$var logic 4 .* m2\[1\]\[0\]\[3:0\] \$end' v.vcd
