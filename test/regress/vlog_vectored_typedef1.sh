set -x

# vectored/scalared nets with typedef data types must inspect the underlying
# type instead of crashing on V_TYPE_DECL/V_STRUCT_DECL.

cat > ok.sv <<'EOF'
module ok;
  typedef logic [3:0] vec4_t;
  wire vectored vec4_t a;
  wire scalared [3:0] b;
endmodule
EOF
nvc -a ok.sv

cat > bad_scalar_td.sv <<'EOF'
module bad_scalar_td;
  typedef logic bit1_t;
  wire vectored bit1_t a;
endmodule
EOF
if nvc -a bad_scalar_td.sv > bad1.out 2>&1; then
  echo "FAIL: scalar typedef with vectored unexpectedly accepted"
  exit 1
fi
grep -q "vectored and scalared keywords" bad1.out

cat > bad_struct.sv <<'EOF'
module bad_struct;
  typedef struct packed { logic a, b; } st_t;
  wire scalared st_t s;
endmodule
EOF
if nvc -a bad_struct.sv > bad2.out 2>&1; then
  echo "FAIL: packed struct without packed dim unexpectedly accepted"
  exit 1
fi
grep -q "vectored and scalared keywords" bad2.out
