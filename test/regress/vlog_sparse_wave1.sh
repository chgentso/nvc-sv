set -e

nvc -a $TESTDIR/regress/vlog_sparse_wave1.sv
nvc -e vlog_sparse_wave1

# 1. FST dump with --dump-arrays: warning naming sparse array, no crash, valid FST
nvc -r --wave=out.fst --dump-arrays vlog_sparse_wave1 > fst.log 2>&1
cat fst.log
grep -q "^PASSED$" fst.log
grep -qF "Warning: sparse array ':vlog_sparse_wave1:memory' is not dumped to waveforms" fst.log
if grep -q "not dumped to the waveform:" fst.log; then
  echo "FAIL: unexpected ARRAY_OFF/ARRAY_OVERSIZE note for sparse array"
  exit 1
fi
test -s out.fst
fstdump out.fst > fst.dump
grep -q 'vlog_sparse_wave1\.clk' fst.dump
grep -q 'vlog_sparse_wave1\.cnt' fst.dump

# 2. VCD dump: same warning, no crash, valid VCD with clk/cnt
nvc -r --wave=out.vcd --format=vcd vlog_sparse_wave1 > vcd.log 2>&1
cat vcd.log
grep -q "^PASSED$" vcd.log
grep -qF "Warning: sparse array ':vlog_sparse_wave1:memory' is not dumped to waveforms" vcd.log
test -s out.vcd
grep -q '\$var .* clk' out.vcd
grep -q '\$var .* cnt' out.vcd

# 3. Toggle coverage (including memories) on a sparse array: clean pass, no overflow
rm -rf work
nvc -a $TESTDIR/regress/vlog_sparse_wave1.sv
nvc -e --cover=toggle,include-mems vlog_sparse_wave1
nvc -r vlog_sparse_wave1 > cov.log 2>&1
cat cov.log
grep -q "^PASSED$" cov.log
nvc --cover-export --format=xml -o cov.xml vlog_sparse_wave1.ncdb
grep -q 'vlog_sparse_wave1\.clk\.BIN_0_TO_1' cov.xml
grep -q 'vlog_sparse_wave1\.cnt' cov.xml
