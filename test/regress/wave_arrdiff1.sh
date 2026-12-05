set -xe

# An array dumped with --dump-arrays writes only the elements which
# changed: a value change of every element on every write made large arrays
# slow, and enumeration elements were written again unchanged

nvc -a $TESTDIR/regress/wave_arrdiff1.vhd -e wave_arrdiff1
nvc -r --wave=a.fst --dump-arrays wave_arrdiff1

fstdump -o a.dump a.fst
cat > expect.txt <<EOT
#0 wave_arrdiff1.n[3] 00000000000000000000000000000000
#0 wave_arrdiff1.n[2] 00000000000000000000000000000000
#0 wave_arrdiff1.n[1] 00000000000000000000000000000000
#0 wave_arrdiff1.n[0] 00000000000000000000000000000000
#0 wave_arrdiff1.s[3] idle
#0 wave_arrdiff1.s[2] idle
#0 wave_arrdiff1.s[1] idle
#0 wave_arrdiff1.s[0] idle
#1000000 wave_arrdiff1.s[1] busy
#1000000 wave_arrdiff1.n[2] 00000000000000000000000000000101
#2000000 wave_arrdiff1.s[3] done
#3000000 wave_arrdiff1.s[1] done
#3000000 wave_arrdiff1.n[0] 00000000000000000000000000000001
EOT
diff -u expect.txt a.dump
