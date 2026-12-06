set -xe

# The limits of --dump-arrays and --dump-arrays-bits for memories, and an
# include glob which names one exactly (wave_vlog_mem5.sv)

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/wave_vlog_mem5.sv -e wave_vlog_mem5

note='Note: not dumped to the waveform:'

# The default limit of 1M bits per array dumps smaller memories and leaves out the largest
nvc -r --wave=a.fst wave_vlog_mem5 > a.out 2>&1
grep -qF "$note 1 array over the limits of --dump-arrays (1048576 bits per array and 16777216 in total): :wave_vlog_mem5:huge;" a.out
fstdump -o a.dump a.fst
grep -q '^#15000000 wave_vlog_mem5.big.big\[3\]\[31:0\] 00000000000000000000000000000001$' a.dump
grep -q '^#0 wave_vlog_mem5.g\[17\].r.r\[15\]\[7:0\] xxxxxxxx$' a.dump
if grep -q 'huge' a.dump; then exit 1; fi

# --dump-arrays without N removes the size limits
nvc -r --wave=all.fst --dump-arrays wave_vlog_mem5 > all.out 2>&1
if grep -q 'not dumped' all.out; then exit 1; fi
fstdump -o all.dump all.fst
grep -q '^#15000000 wave_vlog_mem5.huge.huge\[65534\]\[31:0\] 00000001000000010000000100000001$' all.dump

# An include with the full name dumps it whatever its size, and only it
nvc -r --wave=b.fst --include=':wave_vlog_mem5:*' \
    --include=':wave_vlog_mem5:huge' wave_vlog_mem5 > b.out 2>&1
if grep -q 'not dumped' b.out; then exit 1; fi
fstdump -o b.dump b.fst
grep -q '^#5000000 wave_vlog_mem5.huge.huge\[65535\]\[31:0\] 00000000000000000000000000000000$' b.dump
grep -q '^#15000000 wave_vlog_mem5.huge.huge\[65534\]\[31:0\] 00000001000000010000000100000001$' b.dump
test $(grep -c '^#15000000 wave_vlog_mem5.huge' b.dump) = 1

# With --dump-arrays=0 too, also from the fast engine
nvc -e --sv-engine=fast wave_vlog_mem5 -r --wave=f.fst --dump-arrays=0 \
    --include=':wave_vlog_mem5:huge' --include=':wave_vlog_mem5:cnt' > f.out 2>&1
if grep -q 'not dumped' f.out; then exit 1; fi
fstdump -o f.dump f.fst
grep -q '^#15000000 wave_vlog_mem5.huge.huge\[65534\]\[31:0\] 00000001000000010000000100000001$' f.dump

# Lower limits: 128 bits per array and 2048 in total, reached after the
# first 128-bit memory and 15 of the 18 in the generate loop
nvc -r --wave=c.fst --dump-arrays-bits=128 wave_vlog_mem5 > c.out 2>&1
grep -qF "$note 5 arrays over the limits of --dump-arrays (128 bits per array and 2048 in total): :wave_vlog_mem5:big, :wave_vlog_mem5:huge, :wave_vlog_mem5:g[15]:r, :wave_vlog_mem5:g[16]:r and 1 more;" c.out
fstdump -o c.dump c.fst
grep -q 'wave_vlog_mem5.g\[14\].r.r\[0\]' c.dump
if grep -q 'wave_vlog_mem5.g\[15\].r' c.dump; then exit 1; fi

# A limit on the number of elements
nvc -r --wave=d.fst --dump-arrays=16 wave_vlog_mem5 > d.out 2>&1
grep -qF "$note 2 arrays over the limits of --dump-arrays (16 elements, 1048576 bits per array and 16777216 in total): :wave_vlog_mem5:big, :wave_vlog_mem5:huge;" d.out

# With --access=auto only the dumped memories are kept visible
nvc -r --wave=e.fst --access-report=e.txt wave_vlog_mem5 > e.out 2>&1
grep -q '^r  wave_vlog_mem5.big  --wave' e.txt
grep -q '^-  wave_vlog_mem5.huge ' e.txt
nvc -r --wave=g.fst --dump-arrays=0 --include=':wave_vlog_mem5:huge' --access-report=g.txt \
    wave_vlog_mem5 > g.out 2>&1
grep -q '^r  wave_vlog_mem5.huge  --wave' g.txt
grep -q '^-  wave_vlog_mem5.big ' g.txt
