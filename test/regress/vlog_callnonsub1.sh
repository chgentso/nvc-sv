set -e

# A call of a name which is not a subroutine is reported wherever it is

check() {
  cat > t.sv
  nvc -a t.sv > err.txt 2>&1 && exit 1
  grep "$1" err.txt
}

check "'c1' is not a task" <<'EOS'
module t1;
  parameter c1 = 1;
  initial c1();
endmodule
EOS

check "'e' is not a task" <<'EOS'
module t2;
  enum { e } s;
  initial e;
endmodule
EOS

check "'tsb' is not a function" <<'EOS'
module t3;
  function int f();
    return tsb();
  endfunction
  logic tsb;
endmodule
EOS

check "'num1' is not a function" <<'EOS'
module t4;
  parameter num1 = 201;
  let display() = num1();
  initial $display(display());
endmodule
EOS

check "'w' is not a function" <<'EOS'
module t5;
  function int f();
    return w();
  endfunction
  wire w;
endmodule
EOS

echo PASSED
