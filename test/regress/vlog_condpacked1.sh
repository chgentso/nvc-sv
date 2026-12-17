set -e

# (c ? struct : struct) >> k is evaluated at the width of the structure in
# every engine (IEEE 1800-2017 11.4.11, 11.6.1)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
r2 0010011101001100000110000011000001101 b aaaa w 1555555556 un f0 eq 1
r2 0010011101001100000110000011000001101 b 60c1 w 04e983060e un 0f eq 1
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  NVC_SV_CORE_DUMP=1 nvc --work=w -a $TESTDIR/regress/vlog_condpacked1.sv \
    -e $eng vlog_condpacked1 -r > raw.txt 2>&1
  grep '^r2 ' raw.txt > out.txt
  diff -u expect.txt out.txt
done

# the core engine built the design module
grep -q "^SVCORE: 1 regions" raw.txt
echo PASSED
