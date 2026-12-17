set -e

# A dimension written as a size [N] has N elements and N shall be
# positive (IEEE 1800-2017 7.4.2): with N a parameter this is checked in
# each instance, and a branch of a generate block that is not taken is
# not checked

check() {
  cat > t.sv
  nvc -a t.sv $2 > err.txt 2>&1 && exit 1
  grep "$1" err.txt
}

check "size of an unpacked array dimension must be positive" <<'EOS'
module t1;
  int a [0];
endmodule
EOS

check "dimension 1 of 'x' must be positive but is 0" "-e t2" <<'EOS'
module t2_sub #(parameter int N = 2) ();
  int x [N];
endmodule
module t2;
  t2_sub #(.N(2)) a ();
  t2_sub #(.N(0)) b ();
endmodule
EOS

check "dimension 2 of 'y' must be positive but is -3" "-e t3" <<'EOS'
module t3_sub #(parameter int M = 1) (input logic [1:0] in [2]);
  logic [3:0] y [2][M];
endmodule
module t3;
  logic [1:0] w [2];
  t3_sub #(.M(-3)) b (.in(w));
endmodule
EOS

check "dimension 1 of 'in' must be positive but is 0" "-e t4" <<'EOS'
module t4_sub #(parameter int N = 2) (input logic [1:0] in [N]);
endmodule
module t4;
  logic [1:0] w [0:-1];
  t4_sub #(.N(0)) b (.in(w));
endmodule
EOS

check "dimension 1 of 'z' must be positive but is 0" "-e t5" <<'EOS'
module t5 #(parameter int N = 0);
  if (N >= 0) begin : g
    int z [N];
  end
endmodule
EOS

check "dimension 1 of 'p' must be positive but is 0" <<'EOS'
module t6;
  localparam int N = 0;
  parameter int p [N] = '{default: 1};
endmodule
EOS

check "dimension 1 of 'l' must be positive but is 0" "-e t7" <<'EOS'
module t7 #(parameter int N = 0);
  task automatic t;
    int l [N];
  endtask
endmodule
EOS

# A default of zero that every instance overrides, a branch not taken
# and a range [N-1:0] which has two elements for N = 0 are not errors
cat > t.sv <<'EOS'
module t8_sub #(parameter int N = 0) ();
  int x [N];
  logic [7:0] r [N-1:0];
  if (N > 2) begin : g
    int z [N - 3];
  end
  initial $display("N=%0d %0d %0d", N, $size(x), $size(r));
endmodule
module t8;
  t8_sub #(.N(2)) a ();
  t8_sub #(.N(4)) b ();
  t8_sub #(.N(1)) c ();
endmodule
EOS
nvc -a t.sv -e t8 -r > out.txt 2>&1
cat out.txt
grep -q "N=2 2 2" out.txt
grep -q "N=4 4 4" out.txt
grep -q "N=1 1 1" out.txt

echo PASSED
