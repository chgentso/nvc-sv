set -x

# IEEE 1800-2017 13.4.1: a void function cannot be called in an expression
# (such as an argument to $sformatf or RHS of an assignment), while calling
# it as a statement remains valid.

cat > ok_void_stmt.sv <<'EOF'
class Helper;
  int seen = 0;
  function void bump();
    seen++;
  endfunction
endclass

module ok_void_stmt;
  int hit = 0;
  function void touch();
    hit = 1;
  endfunction

  initial begin
    Helper h = new();
    touch();
    h.bump();
    if (hit !== 1 || h.seen !== 1) $fatal(1, "void call failed");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_void_stmt.sv
nvc -e ok_void_stmt
nvc -r ok_void_stmt

cat > bad_void_sfmt.sv <<'EOF'
function void noop();
endfunction

module bad_void_sfmt;
  string s;
  initial begin
    s = $sformatf("%p", noop());
  end
endmodule
EOF
if nvc -a bad_void_sfmt.sv > bad1.out 2>&1; then
  echo "FAIL: void function in \$sformatf unexpectedly accepted"
  exit 1
fi
grep -q "void function 'noop' cannot be called in an expression" bad1.out

cat > bad_void_meth.sv <<'EOF'
class C;
  function void step();
  endfunction
endclass

module bad_void_meth;
  int x;
  initial begin
    C c = new();
    x = c.step();
  end
endmodule
EOF
if nvc -a bad_void_meth.sv > bad2.out 2>&1; then
  echo "FAIL: void method in assignment unexpectedly accepted"
  exit 1
fi
grep -q "void function 'step' cannot be called in an expression" bad2.out
