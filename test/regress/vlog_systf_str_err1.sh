set -x

# System functions and tasks expecting string arguments accept string and
# packed integral expressions, and reject real or unpacked-array arguments.

cat > ok_str_args.sv <<'EOF'
module ok_str_args;
  logic [8*4-1:0] plus = "TEST";
  string s = "42";
  int v, rc;
  initial begin
    rc = $test$plusargs(plus);
    rc = $sscanf(s, "%d", v);
    if (rc !== 1 || v !== 42) $fatal(1, "sscanf failed: rc=%0d v=%0d", rc, v);
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_str_args.sv
nvc -e ok_str_args
nvc -r ok_str_args

check_err() {
  name="$1"
  body="$2"
  cat > "${name}.sv" <<EOF
module ${name};
  real r;
  int arr[4];
  int x;
  initial begin
    ${body}
  end
endmodule
EOF
  if nvc -a "${name}.sv" > "${name}.out" 2>&1; then
    echo "FAIL: ${name} unexpectedly accepted"
    exit 1
  fi
  if ! grep -q "must be a string or integral expression" "${name}.out"; then
    echo "FAIL: ${name} missing expected diagnostic"
    cat "${name}.out"
    exit 1
  fi
}

check_err bad_fopen_real "x = \$fopen(r);"
check_err bad_plusarg_real "x = \$value\$plusargs(r, x);"
check_err bad_sscanf_arr "x = \$sscanf(arr, \"%d\", x);"
check_err bad_fscanf_arr "x = \$fscanf(x, arr, x);"
