set -xe

# The note about memories left out of the waveform is the same in every
# engine (wave_vlog_mem1.sv)

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_mem1.sv -e wave_vlog_mem1

nvc -e --rtl-islands=off wave_vlog_mem1 -r --wave=k.fst --dump-arrays=0 > k.out 2>&1
grep -q 'not dumped to the waveform: 6 unpacked arrays' k.out
grep 'not dumped to the waveform' k.out > k.note

nvc -e --rtl-islands=module wave_vlog_mem1 -r --wave=i.fst --dump-arrays=0 > i.out 2>&1
grep 'not dumped to the waveform' i.out > i.note
cmp k.note i.note

nvc -e --sv-engine=fast wave_vlog_mem1 -r --wave=f.fst --dump-arrays=0 > f.out 2>&1
grep 'not dumped to the waveform' f.out > f.note
cmp k.note f.note

nvc -e --sv-engine=auto wave_vlog_mem1 -r --wave=a.fst --dump-arrays=0 > a.out 2>&1
grep 'not dumped to the waveform' a.out > a.note
cmp k.note a.note
