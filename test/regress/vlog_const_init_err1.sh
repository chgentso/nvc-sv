set -x

# IEEE 1800-2017 8.19: static const class properties (global constants) must
# have an initializer; non-static class instance constants may be initialized
# in the constructor, and non-class const variables default-initialize.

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
  const static int m_def;
  function automatic int f();
    const static int fs;
    const automatic int fa;
    return fs + fa;
  endfunction
  initial begin
    automatic C c = new(5);
    const int b_k = 9;
    const automatic int b_def;
    if (m_k !== 42 || m_def !== 0 || b_k !== 9 || b_def !== 0 || f() !== 0
        || c.inst_k !== 5 || C::glob_k !== 7)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_const.sv
nvc -e ok_const
nvc -r ok_const

cat > bad_const_class.sv <<'EOF'
class BadConst;
  static const int x;
endclass
EOF
if nvc -a bad_const_class.sv > err1.out 2>&1; then
  echo "FAIL: uninitialized static const class property unexpectedly accepted"
  exit 1
fi
grep -q "constant variable 'x' must have an initializer" err1.out
