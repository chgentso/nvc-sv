set -e

# A top-level module with an interface port says what to do

cat > t.sv <<'EOS'
interface ifc;
  logic v;
endinterface
module dut(ifc p);
endmodule
module tb;
  ifc i ();
  dut u (i);
endmodule
EOS

nvc -a t.sv
nvc -e tb
nvc -e dut > err.txt 2>&1 && exit 1
grep "top-level module 'dut' has interface port 'p' which cannot be left" err.txt
grep "elaborate the module which instantiates 'dut'" err.txt
echo PASSED
