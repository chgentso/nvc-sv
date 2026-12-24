set -x

# IEEE 1800-2017 6.19.5, 7.9.10, 7.12, 13.5.4:
# - named and empty arguments are disallowed in built-in methods
# - enum method argument counts
# - wildcard associative arrays disallow first/last/next/prev, *_index, and item.index
# - array reduction methods require integral elements/with-expr
# - array sort/rsort/min/max require comparable elements/with-expr
# - array find* methods require a with clause; reverse/shuffle take 0 args

cat > ok_meth.sv <<'EOF'
module ok_meth;
  typedef enum { E0, E1, E2 } e_t;
  typedef struct { int x; int y; } pt_t;

  initial begin
    automatic e_t e = E0;
    automatic int a[] = '{3, 1, 2};
    automatic pt_t p[] = '{'{2, 1}, '{1, 5}};
    automatic int r[$];
    e = e.next(1);
    if (e != E1 || e.num() != 3)
      $fatal(1, "enum failed");
    if (a.sum() != 6)
      $fatal(1, "sum failed");
    p.sort() with (item.x);
    if (p[0].x != 1)
      $fatal(1, "sort failed");
    r = a.find() with (item > 1);
    if (r.size() != 2)
      $fatal(1, "find failed");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_meth.sv
nvc -e ok_meth
nvc -r ok_meth

cat > bad_named.sv <<'EOF'
module bad_named;
  string s = "abcd", r;
  initial r = s.substr(.a(0), .b(1));
endmodule
EOF
if nvc -a bad_named.sv > err1.out 2>&1; then
  echo "FAIL: named arg in builtin method accepted"
  exit 1
fi
grep -q "named argument is not allowed" err1.out

cat > bad_empty.sv <<'EOF'
module bad_empty;
  string s = "abcd", r;
  initial r = s.substr(,);
endmodule
EOF
if nvc -a bad_empty.sv > err2.out 2>&1; then
  echo "FAIL: empty arg in builtin method accepted"
  exit 1
fi
grep -q "empty argument is not allowed" err2.out

cat > bad_enum_args.sv <<'EOF'
module bad_enum_args;
  typedef enum { A, B } e_t;
  e_t e;
  initial e = e.first(1);
endmodule
EOF
if nvc -a bad_enum_args.sv > err3.out 2>&1; then
  echo "FAIL: extra arg to enum first accepted"
  exit 1
fi
grep -q "expects at most 0 arguments" err3.out

cat > bad_wild_first.sv <<'EOF'
module bad_wild_first;
  int aa[*];
  int k;
  initial void'(aa.first(k));
endmodule
EOF
if nvc -a bad_wild_first.sv > err4.out 2>&1; then
  echo "FAIL: first on wildcard assoc accepted"
  exit 1
fi
grep -q "wildcard index type" err4.out

cat > bad_wild_idx.sv <<'EOF'
module bad_wild_idx;
  int aa[*];
  int q[$];
  initial q = aa.find() with (item.index > 0);
endmodule
EOF
if nvc -a bad_wild_idx.sv > err5.out 2>&1; then
  echo "FAIL: item.index on wildcard assoc accepted"
  exit 1
fi
grep -q "wildcard index type" err5.out

cat > bad_sum_real.sv <<'EOF'
module bad_sum_real;
  real r[];
  initial void'(r.sum());
endmodule
EOF
if nvc -a bad_sum_real.sv > err6.out 2>&1; then
  echo "FAIL: sum on real array accepted"
  exit 1
fi
grep -q "integral" err6.out

cat > bad_sort_struct.sv <<'EOF'
module bad_sort_struct;
  typedef struct { int a; string b; } s_t;
  s_t arr[];
  initial arr.sort();
endmodule
EOF
if nvc -a bad_sort_struct.sv > err7.out 2>&1; then
  echo "FAIL: sort on struct array accepted"
  exit 1
fi
grep -q "comparable" err7.out

cat > bad_find_nowith.sv <<'EOF'
module bad_find_nowith;
  int a[];
  int q[$];
  initial q = a.find();
endmodule
EOF
if nvc -a bad_find_nowith.sv > err8.out 2>&1; then
  echo "FAIL: find without with accepted"
  exit 1
fi
grep -q "requires a 'with' clause" err8.out
