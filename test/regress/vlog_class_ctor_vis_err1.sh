set -x

# IEEE 1800-2017 8.17, 8.18:
# - derived class must pass required base constructor arguments via super.new or extends(...)
# - local/protected member and constructor access visibility is enforced

cat > ok_ctor_vis.sv <<'EOF'
class Base;
  protected int pval;
  local static int secret = 7;
  protected function new(int x);
    pval = x;
  endfunction
  static function int get_secret();
    return secret;
  endfunction
endclass

class Derived extends Base;
  function new(int x);
    super.new(x + 1);
  endfunction
  function int read_p();
    return pval;
  endfunction
endclass

class ExtArg extends Base(10);
endclass

module ok_ctor_vis;
  initial begin
    automatic Derived d = new(4);
    automatic ExtArg e = new();
    if (d.read_p() !== 5 || e.read_p() !== 10 || Base::get_secret() !== 7)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_ctor_vis.sv
nvc -e ok_ctor_vis
nvc -r ok_ctor_vis

cat > bad_super_missing.sv <<'EOF'
class A;
  function new(int i); endfunction
endclass
class B extends A;
endclass
EOF
if nvc -a bad_super_missing.sv > err1.out 2>&1; then
  echo "FAIL: missing super.new args accepted"
  exit 1
fi
grep -q "must provide arguments for base class" err1.out

cat > bad_local_ctor.sv <<'EOF'
class A;
  local function new(); endfunction
endclass
module bad_local_ctor;
  initial begin
    automatic A a = new();
  end
endmodule
EOF
if nvc -a bad_local_ctor.sv > err2.out 2>&1; then
  echo "FAIL: local constructor call accepted"
  exit 1
fi
grep -q "declared 'local'" err2.out

cat > bad_local_static.sv <<'EOF'
class Base;
  static local int sl = 1;
endclass
module bad_local_static;
  int x;
  initial x = Base::sl;
endmodule
EOF
if nvc -a bad_local_static.sv > err3.out 2>&1; then
  echo "FAIL: local static member access accepted"
  exit 1
fi
grep -q "local member of class" err3.out

cat > bad_prot_rand.sv <<'EOF'
class C;
  protected int a;
  rand bit b;
endclass
class T;
  function void f();
    C c = new();
    void'(c.randomize() with { a == 3; b == 1'b1; });
  endfunction
endclass
EOF
if nvc -a bad_prot_rand.sv > err4.out 2>&1; then
  echo "FAIL: protected member access in inline constraint accepted"
  exit 1
fi
grep -q "protected member" err4.out
