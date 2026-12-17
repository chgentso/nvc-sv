set -e

# A signed literal wider than 64 bits is zero extended in an unsigned
# expression in every engine (IEEE 1800-2017 11.8.2)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
a 00000000000000001ffffffffffffffff
b 00000000000000001ffffffffffffffff
c 00000000f00000000000000000000000a
q 00000000000000002000000000000000b
n 1ffffffffffffffffffffffffffffffff
s 1ffffffffffffffffffffffffffffffff
k 00000000000000001ffffffffffffffff
e 00000000000000001ffffffffffffffff
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  NVC_SV_CORE_DUMP=1 nvc --work=w -a $TESTDIR/regress/vlog_widesign1.sv \
    -e $eng vlog_widesign1 -r > raw.txt 2>&1
  grep -E '^[a-z] [0-9a-fxz]+$' raw.txt > out.txt
  diff -u expect.txt out.txt
done

# the core engine built the design module
grep -q "^SVCORE: 1 regions" raw.txt
echo PASSED
