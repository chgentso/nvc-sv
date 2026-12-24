set -x

# IEEE 1800-2017 8.6, 8.20, 8.24, 18.6.1, A.1.9:
# - pure/extern qualifiers must precede other class item qualifiers
# - out-of-block class methods cannot have static lifetime
# - out-of-block method return type must match prototype
# - inherited virtualness applies across intermediate non-virtual overrides
# - virtual method override visibility must match superclass
# - pre_randomize/post_randomize must be public non-static void functions with 0 args

cat > ok_methods.sv <<'EOF'
class Base;
  virtual protected function int f(int x);
    return x + 1;
  endfunction
  function void pre_randomize();
  endfunction
  extern function int g();
endclass

function int Base::g();
  return 42;
endfunction

class Derived extends Base;
  protected function int f(int x);
    return x + 2;
  endfunction
  function int call_f();
    return f(3);
  endfunction
endclass

module ok_methods;
  initial begin
    automatic Derived d = new();
    if (d.call_f() !== 5 || d.g() !== 42)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_methods.sv
nvc -e ok_methods
nvc -r ok_methods

cat > bad_qual_order.sv <<'EOF'
virtual class C;
  protected pure virtual function void run();
endclass
EOF
if nvc -a bad_qual_order.sv > err1.out 2>&1; then
  echo "FAIL: out-of-order pure qualifier accepted"
  exit 1
fi
grep -q "'pure' must come first" err1.out

cat > bad_ext_static.sv <<'EOF'
class C;
  extern task t();
endclass
task static C::t();
endtask
EOF
if nvc -a bad_ext_static.sv > err2.out 2>&1; then
  echo "FAIL: out-of-block static lifetime method accepted"
  exit 1
fi
grep -q "static lifetime" err2.out

cat > bad_ext_ret.sv <<'EOF'
class C;
  extern function int f();
endclass
function void C::f();
endfunction
EOF
if nvc -a bad_ext_ret.sv > err3.out 2>&1; then
  echo "FAIL: mismatched extern return type accepted"
  exit 1
fi
grep -q "return type of method" err3.out

cat > bad_virt_chain.sv <<'EOF'
class A;
  extern virtual function void foo();
endclass
class B extends A;
  extern function void foo();
endclass
class C extends B;
  function void foo(int i); endfunction
endclass
function void A::foo(); endfunction
function void B::foo(); endfunction
EOF
if nvc -a bad_virt_chain.sv > err4.out 2>&1; then
  echo "FAIL: mismatched inherited virtual method accepted"
  exit 1
fi
grep -q "different number of arguments" err4.out

cat > bad_virt_vis.sv <<'EOF'
class A;
  virtual protected function void f(); endfunction
endclass
class B extends A;
  virtual function void f(); endfunction
endclass
EOF
if nvc -a bad_virt_vis.sv > err5.out 2>&1; then
  echo "FAIL: virtual visibility mismatch accepted"
  exit 1
fi
grep -q "visibility does not match" err5.out

cat > bad_prerand.sv <<'EOF'
class A;
  protected function void pre_randomize(); endfunction
endclass
EOF
if nvc -a bad_prerand.sv > err6.out 2>&1; then
  echo "FAIL: protected pre_randomize accepted"
  exit 1
fi
grep -q "public non-static void function" err6.out
