set -e

# A member of an unpacked structure set by an assignment pattern holds a
# copy of the value in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
struct: '{r:3} '{r:1.5} '{r:2}
string: abc abc zz
queue: '{1, 7} '{1, 2} '{9, 2}
handle: 5 5
k=1100: 1100 0000
k=0101: 0101 0000
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  nvc --work=w -a $TESTDIR/regress/vlog_patcopy1.sv \
    -e $eng vlog_patcopy1 -r > raw.txt 2>&1
  grep -E '^(struct|string|queue|handle|k=)' raw.txt > out.txt
  diff -u expect.txt out.txt
done

echo PASSED
