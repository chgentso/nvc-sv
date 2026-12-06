set -xe

# With --access=auto, --wave keeps memories within budget visible, while
# --dump-arrays=0 hides them again (wave_vlog_mem1.sv)

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_mem1.sv -e wave_vlog_mem1

# Default --wave dumps the small memories, so they are visible
nvc -r --wave=def.fst --access-report=def.txt wave_vlog_mem1 > def.out 2>&1
grep -q '^r  wave_vlog_mem1.cnt  --wave' def.txt
grep -q '^r  wave_vlog_mem1.m1  --wave' def.txt

# With --dump-arrays=0, --wave does not keep the memories visible
nvc -r --wave=a.fst --dump-arrays=0 --access-report=a.txt wave_vlog_mem1 > a.out 2>&1
grep -q '^r  wave_vlog_mem1.cnt  --wave' a.txt
if grep -q '^r  wave_vlog_mem1.m[0-9]' a.txt; then exit 1; fi
grep -q '^-  wave_vlog_mem1.m1 ' a.txt

# An explicit --access still applies to a memory
nvc -r --wave=c.fst --dump-arrays=0 --access='r:wave_vlog_mem1.m2' --access-report=c.txt \
    wave_vlog_mem1 > c.out 2>&1
grep -q '^r  wave_vlog_mem1.m2  --access=r:wave_vlog_mem1.m2' c.txt
grep -q '^-  wave_vlog_mem1.m1 ' c.txt
