set -e

# %p shows a conditional expression of unpacked arrays element by
# element in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat > expect.txt <<'EOS'
int: '{1, 2} '{3,4}
typedef: '{7, 8}
string: '{"x", "y"}
queue: '{1}
2d: '{'{1, 2}, '{3, 4}}
nested: '{3, 4}
sformatf: '{3, 4}
x: '{1, 2} '{"x", ""} '{'{1, 0}, '{3, 4}}
dut x: '{1, x, x}
dut 0: '{1, 5, 6}
EOS

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" \
           "--sv-engine=core"; do
  nvc --work=w -a $TESTDIR/regress/vlog_condfmt1.sv \
    -e $eng vlog_condfmt1 -r > raw.txt 2>&1
  grep -E '^(int|typedef|string|queue|2d|nested|sformatf|x|dut)' raw.txt \
    > out.txt
  diff -u expect.txt out.txt
done

echo PASSED
