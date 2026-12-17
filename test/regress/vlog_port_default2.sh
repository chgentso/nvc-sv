set -e

# Only an input port can have a default value (IEEE 1800-2017 A.2.1.2)

cat > t.sv <<'EOS'
module t(inout logic a = 1, inout wire b = 0, input c = 1);
endmodule
EOS

nvc -a t.sv > err.txt 2>&1 && exit 1
grep "inout port 'a' cannot have a default or initial value" err.txt
grep "inout port 'b' cannot have a default or initial value" err.txt
grep -v "port 'c'" err.txt
echo PASSED
