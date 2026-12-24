set -x

# IEEE 1800-2017 6.19, 6.20.2, 7.8.1:
# - unpacked array parameters require an explicit data type
# - enum values must fit in the enum's base type
# - associative array index cannot be an inline type decl or contain real/[*]
# - parameter of unpacked struct type cannot take a scalar default

cat > ok_pe.sv <<'EOF'
typedef struct { int a; } key_t;
typedef struct { byte tag; int map[*]; } wild_key_t;

module ok_pe;
  parameter int arr[2] = '{1, 2};
  parameter [3:0] rarr[0:2] = '{4'd1, 4'd2, 4'd3};
  localparam signed [7:0] sarr[2] = '{-8'sd2, 8'sd5};
  enum logic [1:0] { E0 = 0, E3 = 3 } e;
  enum bit signed [1:0] { S_MIN = -2, S_MAX = 1 } s;
  int aa[key_t];
  int aa_w[wild_key_t];
  initial begin
    e = E3;
    s = S_MIN;
    if (arr[0] !== 1 || rarr[2] !== 4'd3 || sarr[0] !== -8'sd2
        || e !== 3 || s !== -2)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_pe.sv
nvc -e ok_pe
nvc -r ok_pe

cat > bad_param_arr.sv <<'EOF'
module bad_param_arr;
  parameter p[2] = '{1, 2};
endmodule
EOF
if nvc -a bad_param_arr.sv > err1.out 2>&1; then
  echo "FAIL: implicit unpacked array param accepted"
  exit 1
fi
grep -q "explicit data type" err1.out

cat > bad_enum_oob.sv <<'EOF'
module bad_enum_oob;
  enum logic [1:0] { A = 4 } e;
endmodule
EOF
if nvc -a bad_enum_oob.sv > err2.out 2>&1; then
  echo "FAIL: out-of-range enum value accepted"
  exit 1
fi
grep -q "out of range" err2.out

cat > bad_enum_signed.sv <<'EOF'
module bad_enum_signed;
  enum bit signed [1:0] { A = -3 } e;
endmodule
EOF
if nvc -a bad_enum_signed.sv > err3.out 2>&1; then
  echo "FAIL: out-of-range signed enum value accepted"
  exit 1
fi
grep -q "out of range" err3.out

cat > bad_assoc_inline.sv <<'EOF'
module bad_assoc_inline;
  int a[struct { int x; }];
endmodule
EOF
if nvc -a bad_assoc_inline.sv > err4.out 2>&1; then
  echo "FAIL: inline struct assoc array key accepted"
  exit 1
fi
grep -q "associative array index" err4.out

cat > bad_assoc_real.sv <<'EOF'
module bad_assoc_real;
  typedef struct { real r[2][*]; } rkey_t;
  int a[rkey_t];
endmodule
EOF
if nvc -a bad_assoc_real.sv > err4b.out 2>&1; then
  echo "FAIL: struct with real assoc key accepted"
  exit 1
fi
grep -q "index of an associative array" err4b.out

cat > bad_tparam_struct.sv <<'EOF'
module sub #(parameter type T, parameter T val = 1) ();
endmodule
module bad_tparam_struct;
  typedef struct { int a; } s_t;
  sub #(s_t) u();
endmodule
EOF
nvc -a bad_tparam_struct.sv
if nvc -e bad_tparam_struct > err5.out 2>&1; then
  echo "FAIL: scalar default on unpacked struct type param accepted"
  exit 1
fi
grep -q "unpacked structure parameter" err5.out
