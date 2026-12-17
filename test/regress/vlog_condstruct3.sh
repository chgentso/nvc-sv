set -e

# The conditional operator with unpacked structure operands gives the
# same values in every engine (IEEE 1800-2017 11.4.11)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
c=1: 1010 0011 0001 0101
c=0: 1100 0011 0001 1100
c=x: xxxx 0000 0001 xxxx
c=x: 1010 0011 0001 xxxx
c=x: xxxx 0000 0001 0101
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  nvc --work=w -a $TESTDIR/regress/vlog_condstruct3.sv \
    -e $eng vlog_condstruct3 -r > raw.txt 2>&1
  grep '^c=' raw.txt > out.txt
  diff -u expect.txt out.txt
done

echo PASSED
