set -xe

# Unpacked arrays (memories) within the budget are dumped by default;
# with --dump-arrays=0 they are skipped and one note lists the first few

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_mem1.sv -e wave_vlog_mem1

# Default --wave dumps the small memories without a skip note
nvc -r --wave=def.fst wave_vlog_mem1 > def.out 2>&1
if grep -q 'not dumped' def.out; then exit 1; fi
grep -q '^rd=' def.out
fstdump def.fst | grep -q 'wave_vlog_mem1\.m1\.m1\[0\]'

# With --dump-arrays=0 they are skipped with one note
nvc -r --wave=a.fst --dump-arrays=0 wave_vlog_mem1 > a.out 2>&1
grep -qF 'Note: not dumped to the waveform: 6 unpacked arrays (memories): :wave_vlog_mem1:m1, :wave_vlog_mem1:m2, :wave_vlog_mem1:m3, :wave_vlog_mem1:m4 and 2 more' a.out
grep -q '^rd=' a.out

# The same without the waveform
nvc -r wave_vlog_mem1 > n.out 2>&1
if grep -q 'not dumped' n.out; then exit 1; fi
grep -v -e '^\*\* Note: not dumped' a.out | diff -u n.out -

# An excluded memory is not mentioned
nvc -r --wave=b.fst --dump-arrays=0 --exclude=':wave_vlog_mem1:m1' --exclude=':wave_vlog_mem1:m2' --exclude=':wave_vlog_mem1:m3' --exclude=':wave_vlog_mem1:m4' wave_vlog_mem1 > b.out 2>&1
grep -qF 'Note: not dumped to the waveform: 2 unpacked arrays (memories): :wave_vlog_mem1:m5, :wave_vlog_mem1:m6' b.out
