#!/bin/sh
set -e

# Compilation-unit forward class and typedef declarations must drain before
# their V_NAMESPACE arena is frozen, and frozen forward nodes must never be
# mutated across descriptions or at EOF.

# 1. Valid forward declarations resolved within the same $unit block,
#    including typedef C::T via an incomplete forward typedef.
cat > ok_same_unit.sv <<'EOF'
typedef class C;
typedef interface class IC;
typedef class G;

class Holder;
  C c;
  IC ic;
  G #(7) g;
endclass

class C;
  int baz;
endclass

interface class IC;
  pure virtual function int get();
endclass

class G #(int P = 3);
  static function int val();
    return P;
  endfunction
endclass

module svclass_fwd_unit_ok;
  typedef Fwd;
  typedef Fwd::word_t w_t;
  w_t w;
  class Fwd;
    typedef bit [11:0] word_t;
  endclass

  initial begin
    automatic Holder h = new;
    h.c = new;
    h.c.baz = 9;
    if (h.c.baz !== 9 || G#(7)::val() !== 7 || $bits(w) !== 12)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_same_unit.sv
nvc -e svclass_fwd_unit_ok
nvc -r svclass_fwd_unit_ok | grep -q "PASSED"

# 2. Cross-description forward class typedef: must report an error, not crash
#    on frozen arena.
cat > cross_class.sv <<'EOF'
typedef class C;
module m1;
  C c;
  initial c.baz = 1;
endmodule
class C;
  int baz;
endclass
EOF
if nvc -a cross_class.sv > err2.txt 2>&1; then
  echo "FAIL: cross_class.sv unexpectedly succeeded"
  exit 1
fi
grep -q "forward declaration" err2.txt
if grep -q "frozen arena" err2.txt; then
  echo "FAIL: frozen arena crash in cross_class.sv"
  exit 1
fi

# 3. Cross-description interface class forward typedefs: no frozen arena crash.
cat > cross_iface.sv <<'EOF'
typedef A;
typedef interface class A;
typedef interface class B;
typedef interface class C;

module m2;
  A a;
  B b;
  C c;
endmodule

interface class A;
endclass

interface class B #(parameter int i = 4);
endclass

typedef B#(4) C;
EOF
if nvc -a cross_iface.sv > err3.txt 2>&1; then
  echo "FAIL: cross_iface.sv unexpectedly succeeded"
  exit 1
fi
if grep -q "frozen arena" err3.txt; then
  echo "FAIL: frozen arena crash in cross_iface.sv"
  exit 1
fi

# 4. Cross-description generic class forward typedef: no frozen arena crash.
cat > cross_generic.sv <<'EOF'
typedef class C;
module m3;
  typedef C TC;
  localparam type TD = C;
  TC c1 = new;
  TD d1 = new;
  localparam int p1 = TC::p;
  localparam int p2 = TD::p;
endmodule

class C #(int p = 1);
endclass
EOF
if nvc -a cross_generic.sv > err4.txt 2>&1; then
  echo "FAIL: cross_generic.sv unexpectedly succeeded"
  exit 1
fi
if grep -q "frozen arena" err4.txt; then
  echo "FAIL: frozen arena crash in cross_generic.sv"
  exit 1
fi

# 5. Unresolved bare forward typedef before a syntax error and EOF: no crash.
cat > eof_fwd.sv <<'EOF'
typedef ctrl_reg_t;
parameter CTRL_RESET = $;
endpackage
module shadow # (
  RESVAL
endmodule;
shadow # (CTRL_RESET) (
EOF
if nvc -a eof_fwd.sv > err5.txt 2>&1; then
  echo "FAIL: eof_fwd.sv unexpectedly succeeded"
  exit 1
fi
if grep -q "frozen arena" err5.txt; then
  echo "FAIL: frozen arena crash in eof_fwd.sv"
  exit 1
fi

# 6. Cross-description forward struct typedef: clean sorry, no frozen crash.
cat > cross_struct.sv <<'EOF'
typedef struct S;
module m6;
endmodule
typedef struct { int x; } S;
EOF
if nvc -a cross_struct.sv > err6.txt 2>&1; then
  echo "FAIL: cross_struct.sv unexpectedly succeeded"
  exit 1
fi
grep -q "sorry, forward type declaration" err6.txt
if grep -q "frozen arena" err6.txt; then
  echo "FAIL: frozen arena crash in cross_struct.sv"
  exit 1
fi

# 7. IEEE 1800-2017 6.18: scoped resolution on incomplete forward typedef is
#    only allowed inside a typedef declaration.
cat > incomplete_scope.sv <<'EOF'
module m7;
  typedef C;
  C::T x;
  typedef C::T c_t;
  c_t y;
  class C;
    typedef int T;
  endclass
endmodule
EOF
if nvc -a incomplete_scope.sv > err7.txt 2>&1; then
  echo "FAIL: incomplete_scope.sv unexpectedly succeeded"
  exit 1
fi
grep -q "incomplete forward typedef" err7.txt

# 8. Packed range bounds outside 32-bit signed int range must be rejected.
cat > bad_dim_bound.sv <<'EOF'
module m8;
  logic [-2147483648:-2147483649] a;
endmodule
EOF
if nvc -a bad_dim_bound.sv > err8.txt 2>&1; then
  echo "FAIL: bad_dim_bound.sv unexpectedly succeeded"
  exit 1
fi
grep -q "outside 32-bit signed integer range" err8.txt

echo PASSED
