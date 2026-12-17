set -e

# The conditional operator with unpacked array operands gives the same
# values in every engine (IEEE 1800-2017 11.4.11)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
c=1: 1010 1100 1010 0110 1 1
c=0: 1010 0110 1010 1100 0 1
c=x: 1010 xxxx 1010 xxxx x 1
c=x: 1010 0110 1010 0110 1 1
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  NVC_SV_CORE_DUMP=1 nvc --work=w -a $TESTDIR/regress/vlog_condarray2.sv \
    -e $eng vlog_condarray2 -r > raw.txt 2>&1
  grep '^c=' raw.txt > out.txt
  diff -u expect.txt out.txt
done

# the core engine built the design module
grep -q "^SVCORE: 1 regions" raw.txt
echo PASSED
