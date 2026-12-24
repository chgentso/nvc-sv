set -x

# IEEE 1800-2017 18.5.4, 18.5.5, 18.5.10, 18.5.14, 18.7, 19.4, 19.6:
# - dist weight operators ':=' and ':/' cannot be split by whitespace
# - string variables cannot be used in constraint expressions
# - solve before and disable soft targets must be random variables
# - unique constraint items must be variables with equivalent types
# - obj.randomize() arguments must be simple property names of obj's class
# - coverpoint cannot be crossed with itself; embedded covergroups are const

cat > ok_cons_cov.sv <<'EOF'
`define DIST_C(v) v dist { 8'd1 := 10, [2:4] :/ 20 }
class Sub;
  int x;
  int y;
endclass

class Ok;
  rand bit [7:0] a, b;
  rand int arr[2];
  Sub sub;
  constraint c1 { `DIST_C(a); }
  constraint c2 { unique { a, b }; }
  constraint c3 { solve a before b; }
  covergroup cg;
    cp_a: coverpoint a;
    cp_b: coverpoint b;
    cr: cross cp_a, cp_b;
  endgroup
  function new();
    sub = new();
    cg = new();
  endfunction
endclass

module ok_cons_cov;
  initial begin
    automatic Ok o = new();
    if (!o.randomize())
      $fatal(1, "randomize failed");
    if (o.a === o.b)
      $fatal(1, "unique failed");
    if (!o.randomize(sub.x, o.sub.y))
      $fatal(1, "nested randomize failed");
    o.cg.sample();
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_cons_cov.sv
nvc -e ok_cons_cov
nvc -r ok_cons_cov

cat > bad_dist_split.sv <<'EOF'
class BadDist;
  rand int x;
  constraint c { x dist { 1 : = 5 }; }
endclass
EOF
if nvc -a bad_dist_split.sv > err1.out 2>&1; then
  echo "FAIL: split dist operator accepted"
  exit 1
fi
grep -q "split by whitespace" err1.out

cat > bad_cons_str.sv <<'EOF'
class BadStr;
  string s;
  constraint c { s == "a"; }
endclass
EOF
if nvc -a bad_cons_str.sv > err2.out 2>&1; then
  echo "FAIL: string in constraint accepted"
  exit 1
fi
grep -q "'string' type is not allowed" err2.out

cat > bad_solve_nonrand.sv <<'EOF'
class BadDisable;
  int x;
  constraint c { disable soft x; }
endclass
EOF
if nvc -a bad_solve_nonrand.sv > err3.out 2>&1; then
  echo "FAIL: non-rand disable soft target accepted"
  exit 1
fi
grep -q "must be a random variable" err3.out

cat > bad_unique_type.sv <<'EOF'
class BadUnique;
  rand bit [7:0] a;
  rand bit [3:0] b;
  constraint c { unique { a, b }; }
endclass
EOF
if nvc -a bad_unique_type.sv > err4.out 2>&1; then
  echo "FAIL: mismatched unique types accepted"
  exit 1
fi
grep -q "equivalent types" err4.out

cat > bad_rand_arg.sv <<'EOF'
class A;
  rand int x;
endclass
class B;
  function void f(A a);
    void'(a.randomize((x)));
  endfunction
endclass
EOF
if nvc -a bad_rand_arg.sv > err5.out 2>&1; then
  echo "FAIL: parenthesized randomize arg accepted"
  exit 1
fi
grep -q "simple property name" err5.out

cat > bad_cross_self.sv <<'EOF'
module bad_cross_self;
  covergroup cg with function sample(int x);
    cp: coverpoint x;
    cr: cross cp, cp;
  endgroup
endmodule
EOF
if nvc -a bad_cross_self.sv > err6.out 2>&1; then
  echo "FAIL: coverpoint crossed with itself accepted"
  exit 1
fi
grep -q "duplicate coverpoint" err6.out

cat > bad_emb_cg.sv <<'EOF'
class BadCg;
  bit x;
  covergroup g;
    coverpoint x;
  endgroup
  function void f();
    g = new();
  endfunction
endclass
EOF
if nvc -a bad_emb_cg.sv > err7.out 2>&1; then
  echo "FAIL: embedded covergroup assigned outside constructor accepted"
  exit 1
fi
grep -q "const variable" err7.out
