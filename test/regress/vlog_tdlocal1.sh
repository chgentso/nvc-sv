set -e

# An automatic variable of a typedef'd unpacked array type initialised
# from another array, or assigned one, gets its elements in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
int: '{1, 2} '{5, 6} '{1, 2} '{5, 6}
logic: '{1, 2, 3}
real: '{1.5, 2.5}
string: '{"a", "b"}
k=1100: 0011 1100
k=0101: 0011 0101
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  nvc --work=w -a $TESTDIR/regress/vlog_tdlocal1.sv \
    -e $eng vlog_tdlocal1 -r > raw.txt 2>&1
  grep -E '^(int|logic|real|string|k=)' raw.txt > out.txt
  diff -u expect.txt out.txt
done

echo PASSED
