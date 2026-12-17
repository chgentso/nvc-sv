set -e

# An always_comb block wakes up when what the initial value of a local
# variable reads changes, in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
k=1100: 1100 1100
k=0101: 0101 0101
k=1001: 1001 1001
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  nvc --work=w -a $TESTDIR/regress/vlog_combinit1.sv \
    -e $eng vlog_combinit1 -r > raw.txt 2>&1
  grep '^k=' raw.txt > out.txt
  diff -u expect.txt out.txt
done

echo PASSED
