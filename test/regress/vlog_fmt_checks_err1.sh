set -x

# IEEE 1800-2017 21.2, 21.3.3, 21.3.4.3:
# - $sformatf format arg and $swrite/$sformat target arg must be string/integral
# - format strings reject unknown/incomplete specifiers, missing/empty args,
#   precision on integer specifiers, raw %u/%z on strings/real-unions, and
#   unformatted unpacked arrays/structs
# - $sscanf/$fscanf reject empty args, precision, unknown specifiers, wrong
#   arg counts, and incompatible target variable types

cat > ok_fmt.sv <<'EOF'
module ok_fmt;
  string s, out;
  int i, j;
  real r;
  byte ba[4];
  int arr[2] = '{10, 20};

  initial begin
    s = $sformatf("x=%0d y=%s z=%p", 42, "hi", arr);
    $swrite(out, "v=%0h", 8'ha5);
    $sformat(out, "r=%0.2f %% %m", 1.25);
    if ($sscanf("12 34 abc", "%d %d %s", i, j, ba) != 3)
      $fatal(1, "sscanf failed");
    if (i != 12 || j != 34)
      $fatal(1, "sscanf values mismatch");
    $display(arr);
    $display("PASSED %s", s);
  end
endmodule
EOF
nvc -a ok_fmt.sv
nvc -e ok_fmt
nvc -r ok_fmt

cat > bad_sformatf_real.sv <<'EOF'
module bad_sformatf_real;
  real r;
  string s;
  initial s = $sformatf(r);
endmodule
EOF
if nvc -a bad_sformatf_real.sv > err1.out 2>&1; then
  echo "FAIL: real format arg to $sformatf accepted"
  exit 1
fi
grep -q "format argument" err1.out

cat > bad_swrite_real.sv <<'EOF'
module bad_swrite_real;
  real r;
  initial $swrite(r, "abc");
endmodule
EOF
if nvc -a bad_swrite_real.sv > err2.out 2>&1; then
  echo "FAIL: real output arg to $swrite accepted"
  exit 1
fi
grep -q "cannot have a real type" err2.out

cat > bad_disp_arr.sv <<'EOF'
module bad_disp_arr;
  int ua[3];
  initial $display("%d", ua);
endmodule
EOF
if nvc -a bad_disp_arr.sv > err3.out 2>&1; then
  echo "FAIL: unpacked array with %d in $display accepted"
  exit 1
fi
grep -q "invalid aggregate argument" err3.out

cat > bad_fmt_spec.sv <<'EOF'
module bad_fmt_spec;
  initial $display("%Q", 1);
endmodule
EOF
if nvc -a bad_fmt_spec.sv > err4.out 2>&1; then
  echo "FAIL: unknown format specifier %Q accepted"
  exit 1
fi
grep -q "unknown format specifier" err4.out

cat > bad_fmt_missing.sv <<'EOF'
module bad_fmt_missing;
  string s;
  initial s = $sformatf("%d");
endmodule
EOF
if nvc -a bad_fmt_missing.sv > err5.out 2>&1; then
  echo "FAIL: missing format arg accepted"
  exit 1
fi
grep -q "missing argument" err5.out

cat > bad_fmt_raw.sv <<'EOF'
module bad_fmt_raw;
  typedef union { real r; int a; } ur_t;
  ur_t u;
  initial $display("%u", u);
endmodule
EOF
if nvc -a bad_fmt_raw.sv > err6.out 2>&1; then
  echo "FAIL: %u on real union accepted"
  exit 1
fi
grep -q "invalid argument type" err6.out

cat > bad_scanf_prec.sv <<'EOF'
module bad_scanf_prec;
  string s;
  real r;
  int n;
  initial n = $sscanf(s, "%5.2f", r);
endmodule
EOF
if nvc -a bad_scanf_prec.sv > err7.out 2>&1; then
  echo "FAIL: precision in $sscanf accepted"
  exit 1
fi
grep -q "precision is not allowed" err7.out

cat > bad_scanf_type.sv <<'EOF'
module bad_scanf_type;
  string s;
  real r;
  int n;
  initial n = $sscanf(s, "%s", r);
endmodule
EOF
if nvc -a bad_scanf_type.sv > err8.out 2>&1; then
  echo "FAIL: real target for %s in $sscanf accepted"
  exit 1
fi
grep -q "real variable cannot be used" err8.out
