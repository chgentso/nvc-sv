set -xe

# Unpacked arrays (memories) are not written to the waveform: one note lists
# the first few

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_mem1.sv -e wave_vlog_mem1

nvc -r --wave=a.fst wave_vlog_mem1 > a.out 2>&1
grep -qF 'Note: not dumped to the waveform: 6 unpacked arrays (memories): :wave_vlog_mem1:m1, :wave_vlog_mem1:m2, :wave_vlog_mem1:m3, :wave_vlog_mem1:m4 and 2 more' a.out
grep -q '^rd=' a.out

# The same without the waveform
nvc -r wave_vlog_mem1 > n.out 2>&1
if grep -q 'not dumped' n.out; then exit 1; fi
grep -v -e '^\*\* Note: not dumped' a.out | diff -u n.out -

# An excluded memory is not mentioned
nvc -r --wave=b.fst --exclude=':wave_vlog_mem1:m1' --exclude=':wave_vlog_mem1:m2' --exclude=':wave_vlog_mem1:m3' --exclude=':wave_vlog_mem1:m4' wave_vlog_mem1 > b.out 2>&1
grep -qF 'Note: not dumped to the waveform: 2 unpacked arrays (memories): :wave_vlog_mem1:m5, :wave_vlog_mem1:m6' b.out
