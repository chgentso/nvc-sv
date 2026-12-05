set -xe

# A VHDL array of a million elements dumped with --dump-arrays: the
# per-element temporaries of the format callback are not on the stack
# (nvc raises the stack limit, so the hard limit is lowered to show it).
# Its 32M bits (as written to the dump) are over the default limit of --dump-arrays-bits

nvc -a $TESTDIR/regress/wave_bigarr1.vhd -e wave_bigarr1
(ulimit -Hs 8192; nvc -r --wave=big.fst --dump-arrays --dump-arrays-bits=32M wave_bigarr1)

fstdump -o big.dump big.fst
# Only the elements which changed from zero are of interest
grep -v ' 00000000000000000000000000000000$' big.dump > changed.txt
cat > expect.txt <<EOT
#0 wave_bigarr1.mem[3] 00000000000000000000000000101010
#1000000 wave_bigarr1.mem[1048575] 00000000000000000000000000000111
#2000000 wave_bigarr1.mem[3] 00000000000000000000000000101011
EOT
diff -u expect.txt changed.txt

# With the default limit it is left out with a note
nvc -r --wave=n.fst --dump-arrays --stop-time=1ns wave_bigarr1 > n.out 2>&1
grep -qF 'Note: not dumped to the waveform: 1 array over the limits of --dump-arrays (1048576 bits per array and 16777216 in total): :wave_bigarr1:mem;' n.out
