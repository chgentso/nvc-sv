set -x

# IEEE 1800-2017 6.24.1, 6.16, 7.6, 10.10, 11.4.12, 13.5.2, 13.5.5, 25.9:
# - event and mixed string/non-string operands disallowed in concat
# - virtual interface array concat checks element interface types
# - size cast requires integral operand
# - string variables cannot be part-selected (sliced)
# - associative array parameter cannot be initialized with a string literal
# - compound assignments disallowed on unpacked arrays and real modulo/bitwise
# - excessive replication width rejected
# - chained method calls require parentheses
# - unpacked array assignments check fixed dimension sizes
# - ref queue/dynarray arguments check element type equivalence
# - unpacked structs with differing field types are incompatible

cat > ok_expr.sv <<'EOF'
interface IfA;
  logic sig;
endinterface

module ok_expr;
  IfA ia1();
  IfA ia2[2]();
  virtual IfA va[3];

  string s = "hello";
  string t;
  int a[2] = '{1, 2};
  int b[2];
  real r = 1.5;
  int x;

  initial begin
    va = '{ia1, ia2[0], ia2[1]};
    t = {s, "!"};
    b = a;
    x = int'(r);
    if (s[1] != "e")
      $fatal(1, "string index mismatch");
    if (b[0] != 1 || b[1] != 2)
      $fatal(1, "array mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_expr.sv
nvc -e ok_expr
nvc -r ok_expr

cat > bad_concat_ev.sv <<'EOF'
module bad_concat_ev;
  int i;
  event e;
  initial i = {i, e};
endmodule
EOF
if nvc -a bad_concat_ev.sv > err1.out 2>&1; then
  echo "FAIL: event in concat accepted"
  exit 1
fi
grep -q "event operand" err1.out

cat > bad_concat_str.sv <<'EOF'
module bad_concat_str;
  string s;
  int i;
  initial s = {s, i};
endmodule
EOF
if nvc -a bad_concat_str.sv > err2.out 2>&1; then
  echo "FAIL: mixed string/int concat accepted"
  exit 1
fi
grep -q "mix string and non-string" err2.out

cat > bad_vif_concat.sv <<'EOF'
interface If1;
endinterface
interface If2;
endinterface
module bad_vif_concat;
  virtual If1 v[3];
  If1 i1();
  If2 i2[2]();
  assign v = {i1, i2};
endmodule
EOF
nvc -a bad_vif_concat.sv
if nvc -e bad_vif_concat > err3.out 2>&1; then
  echo "FAIL: mismatched virtual interface array concat accepted"
  exit 1
fi
grep -q "cannot assign an instance of interface" err3.out

cat > bad_width_cast.sv <<'EOF'
module bad_width_cast;
  real r;
  int x;
  initial x = 4'(r);
endmodule
EOF
if nvc -a bad_width_cast.sv > err4.out 2>&1; then
  echo "FAIL: size cast of real accepted"
  exit 1
fi
grep -q "non-integral expression" err4.out

cat > bad_str_slice.sv <<'EOF'
module bad_str_slice;
  string s = "abcd";
  int x;
  initial x = s[1:2];
endmodule
EOF
if nvc -a bad_str_slice.sv > err5.out 2>&1; then
  echo "FAIL: string part-select accepted"
  exit 1
fi
grep -q "part-select of a string" err5.out

cat > bad_assoc_param.sv <<'EOF'
module bad_assoc_param;
  localparam byte m[string] = "abc";
endmodule
EOF
if nvc -a bad_assoc_param.sv > err6.out 2>&1; then
  echo "FAIL: string assigned to assoc param accepted"
  exit 1
fi
grep -q "associative array" err6.out

cat > bad_compound.sv <<'EOF'
module bad_compound;
  int a[2];
  int i;
  initial begin
    a += a;
    i %= 2.5;
  end
endmodule
EOF
if nvc -a bad_compound.sv > err7.out 2>&1; then
  echo "FAIL: invalid compound assignment accepted"
  exit 1
fi
grep -q "compound assignment" err7.out

cat > bad_repl_wide.sv <<'EOF'
module bad_repl_wide;
  wire [7:0] w = { 32'h7fffffff { 8'd0 } };
endmodule
EOF
if nvc -a bad_repl_wide.sv > err8.out 2>&1; then
  echo "FAIL: excessive replication accepted"
  exit 1
fi
grep -q "exceeds maximum vector width" err8.out

cat > bad_chain.sv <<'EOF'
module bad_chain;
  int a[3] = '{1, 2, 3};
  int n;
  initial n = a.unique.size;
endmodule
EOF
if nvc -a bad_chain.sv > err9.out 2>&1; then
  echo "FAIL: parenless chained method accepted"
  exit 1
fi
grep -q "parentheses are required" err9.out

cat > bad_unpacked_sz.sv <<'EOF'
module bad_unpacked_sz;
  int a[2];
  int b[3];
  assign a = b;
endmodule
EOF
if nvc -a bad_unpacked_sz.sv > err10.out 2>&1; then
  echo "FAIL: mismatched unpacked array size accepted"
  exit 1
fi
grep -q "unpacked array size mismatch" err10.out

cat > bad_ref_q.sv <<'EOF'
module bad_ref_q;
  task automatic t(ref logic q[$]);
    q.push_back(1'b0);
  endtask
  int iq[$];
  initial t(iq);
endmodule
EOF
if nvc -a bad_ref_q.sv > err11.out 2>&1; then
  echo "FAIL: inequivalent ref queue arg accepted"
  exit 1
fi
grep -q "not equivalent" err11.out

cat > bad_struct_spec.sv <<'EOF'
module sub #(type T = int);
  struct { T v; } s;
endmodule
module bad_struct_spec;
  sub #(int) u1();
  sub #(real) u2();
  initial u1.s = u2.s;
endmodule
EOF
nvc -a bad_struct_spec.sv
if nvc -e bad_struct_spec > err12.out 2>&1; then
  echo "FAIL: incompatible parameterized unpacked structs accepted"
  exit 1
fi
grep -q "incompatible unpacked struct" err12.out
