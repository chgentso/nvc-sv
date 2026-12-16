set -e

# Range bounds with x or z bits and ranges too large for a signal are
# errors after folding, not crashes or runaway memory

check() {
  cat > t.sv
  nvc -a t.sv $2 > err.txt 2>&1 && exit 1
  grep "$1" err.txt
}

check "range bound must not contain unknown" <<'EOS'
module t1;
  logic [(1/0):0] a;
endmodule
EOS

check "range bound must not contain unknown" "-e t2" <<'EOS'
module t2;
  parameter P = 'z;
  int arr [P];
endmodule
EOS

check "sorry, range \[1:2147483648\] has more elements" <<'EOS'
module t3;
  wire [1:64'd2147483648] a;
endmodule
EOS

check "sorry, packed array has more than the maximum supported" <<'EOS'
module t4;
  bit [1073741824:0][3:0] x;
endmodule
EOS

check "sorry, part-select \[2147483648:0\] has more than" <<'EOS'
module t5;
  reg [31:0] v;
  wire [31:0] w = v[64'd2147483648:0];
endmodule
EOS

check "sorry, array of instances 'bus' has more elements" "-e t6" <<'EOS'
interface ifc;
endinterface
module t6;
  parameter N = 64'd2147483648;
  ifc bus [10][N:0] ();
endmodule
EOS

echo PASSED
