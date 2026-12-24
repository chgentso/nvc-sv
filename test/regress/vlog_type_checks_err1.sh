set -x

# IEEE 1800-2017 6.18, 6.20.2.1, 7.2.2, 7.3.1:
# - packed union members must have equal bit width (unless tagged or soft)
# - forward typedef keyword must match the full typedef declaration
# - unpacked struct member default values must be constant expressions
# - unbounded literal '$' cannot be assigned to a non-integral parameter

cat > ok_types.sv <<'EOF'
typedef struct fwd_s;
typedef struct {
  int a;
  int b;
} fwd_s;

interface param_u_if #(parameter int N = 0) ();
  typedef struct packed {
    logic [$clog2(N)-1:0] idx;
    logic [16-$clog2(N)-1:0] pad;
  } fields_t;
  typedef union packed {
    fields_t f;
    logic [15:0] raw;
  } word_t;
endinterface

module ok_types;
  param_u_if #(4) pif();
  localparam int K = 5;
  union packed {
    logic [7:0] a;
    byte b;
  } u;
  struct {
    int x = K + 1;
    int y = $bits(u);
  } s;
  parameter int P = $;
  initial begin
    if (s.x !== 6 || s.y !== 8 || $bits(pif.word_t) !== 16)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_types.sv
nvc -e ok_types
nvc -r ok_types

cat > bad_union.sv <<'EOF'
module bad_union;
  union packed {
    byte a;
    int b;
  } u;
endmodule
EOF
if nvc -a bad_union.sv > err1.out 2>&1; then
  echo "FAIL: mismatched packed union accepted"
  exit 1
fi
grep -q "same width" err1.out

cat > bad_fwd.sv <<'EOF'
typedef struct bad_s;
typedef int bad_s;
EOF
if nvc -a bad_fwd.sv > err2.out 2>&1; then
  echo "FAIL: mismatched forward typedef accepted"
  exit 1
fi
grep -q "does not match definition" err2.out

cat > bad_struct_def.sv <<'EOF'
module bad_struct_def;
  int v = 1;
  struct {
    int x = v;
  } s;
endmodule
EOF
if nvc -a bad_struct_def.sv > err3.out 2>&1; then
  echo "FAIL: non-constant struct member default accepted"
  exit 1
fi
grep -q "non-constant" err3.out

cat > bad_dollar.sv <<'EOF'
parameter real r = $;
EOF
if nvc -a bad_dollar.sv > err4.out 2>&1; then
  echo "FAIL: unbounded literal assigned to real parameter accepted"
  exit 1
fi
grep -q "unbounded literal" err4.out
