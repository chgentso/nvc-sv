set -xe

# A null array of elements other than characters crashed the waveform
# dumper: it declared no variable for the array but its value change
# callback wrote the first one.  FST and VCD, with and without islands and
# --dump-arrays.

nvc -a $TESTDIR/regress/wave_nullarr1.vhd -e wave_nullarr1

for opt in "" "--dump-arrays"; do
  for isl in on off; do
    if [ $isl = off ]; then
      nvc -e --rtl-islands=off wave_nullarr1
    else
      nvc -e wave_nullarr1
    fi

    nvc -r --wave=w.fst $opt wave_nullarr1
    fstdump -o w.dump w.fst
    grep 'wave_nullarr1\.cnt ' w.dump > cnt.txt
    cat > expect.txt <<EOT
#0 wave_nullarr1.cnt 00000000000000000000000000000000
#1000000 wave_nullarr1.cnt 00000000000000000000000000000001
#2000000 wave_nullarr1.cnt 00000000000000000000000000000010
#3000000 wave_nullarr1.cnt 00000000000000000000000000000011
EOT
    diff -u expect.txt cnt.txt
    if grep -E 'wave_nullarr1\.(iv|bv|rv|tv|av|nv|a2)' w.dump; then exit 1; fi

    nvc -r --wave=w.vcd --format=vcd $opt wave_nullarr1
    grep -q 'var .* cnt ' w.vcd
    if grep -E ' (iv|bv|rv|tv|av|nv|a2)(\[| )' w.vcd; then exit 1; fi
  done
done
