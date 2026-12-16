set -x

# A header of the UVM sources shipped in <prefix>/share/nvc-sv/uvm-src is
# found by `include without -I when nvc is run from an installed prefix.

NVC=$(command -v nvc-sv)
mkdir -p p/bin p/share/nvc-sv/uvm-src
cp $NVC p/bin/nvc-sv
echo '`define UVMSRC1_VALUE 42' > p/share/nvc-sv/uvm-src/uvmsrc1_hdr.svh

p/bin/nvc-sv --work=w -a $TESTDIR/regress/uvmsrc1.sv -e uvmsrc1 -r > out.txt 2>&1
grep -q 'value 42' out.txt

# Without the installed copy the header is still an error
rm p/share/nvc-sv/uvm-src/uvmsrc1_hdr.svh
if p/bin/nvc-sv --work=w2 -a $TESTDIR/regress/uvmsrc1.sv > out2.txt 2>&1; then
   exit 1
fi
grep -q 'cannot find uvmsrc1_hdr.svh' out2.txt
