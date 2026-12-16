set -e

# A task port declared again with a different type

check() {
  cat > t.sv
  nvc -a t.sv > err.txt 2>&1 && exit 1
  grep "$1" err.txt
}

check "inconsistent dimensions for 'x'" <<'EOS'
task t1;
  input [65:0] x;
  real x;
endtask
EOS

check "inconsistent dimensions for 'x'" <<'EOS'
typedef logic [3:0] T2;
task t2;
  input [31:0] x;
  T2 x;
endtask
EOS

check "completely declared port 'r' cannot be declared again" <<'EOS'
class c;
endclass
task t3(int r);
  c r;
endtask
EOS

echo PASSED
