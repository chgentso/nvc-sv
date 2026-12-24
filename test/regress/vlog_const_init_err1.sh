set -x

# IEEE 1800-2017 6.20.6 & 8.19: const variables (other than non-static class
# instance constants initialized in a constructor) must have an initializer.

cat > ok_const.sv <<'EOF'
class C;
  const int inst_k;
  static const int glob_k = 7;
  function new(int v);
    inst_k = v;
  endfunction
endclass

module ok_const;
  const int m_k = 42;
  initial begin
    automatic C c = new(5);
    const int b_k = 9;
    if (m_k !== 42 || b_k !== 9 || c.inst_k !== 5 || C::glob_k !== 7)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_const.sv
nvc -e ok_const
nvc -r ok_const

cat > bad_const_mod.sv <<'EOF'
module bad_const_mod;
  const int x;
endmodule
EOF
if nvc -a bad_const_mod.sv > err1.out 2>&1; then
  echo "FAIL: uninitialized module const unexpectedly accepted"
  exit 1
fi
grep -q "constant variable 'x' must have an initializer" err1.out

cat > bad_const_fn.sv <<'EOF'
module bad_const_fn;
  function automatic int f();
    const static int y;
    return y;
  endfunction
endmodule
EOF
if nvc -a bad_const_fn.sv > err2.out 2>&1; then
  echo "FAIL: uninitialized function static const unexpectedly accepted"
  exit 1
fi
grep -q "constant variable 'y.*' must have an initializer" err2.out
