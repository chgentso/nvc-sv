set -e

# An event port of a module is connected to an event

cat > t.sv <<'EOS'
module s(input event a);
endmodule
module t;
  wire w;
  s u(w);
endmodule
EOS

nvc -a t.sv
nvc -e t > err.txt 2>&1 && exit 1
grep "event port 'a' must be connected to an event" err.txt
echo PASSED
