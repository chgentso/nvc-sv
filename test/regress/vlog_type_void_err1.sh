set -x

# IEEE 1800-2017 6.23: type() on void or void-typed expressions must emit a
# clean diagnostic instead of crashing.

check_err() {
  name="$1"
  pat="$2"
  body="$3"
  cat > "${name}.sv" <<EOF
${body}
EOF
  if nvc -a "${name}.sv" > "${name}.out" 2>&1; then
    echo "FAIL: ${name} unexpectedly accepted"
    exit 1
  fi
  if ! grep -q "$pat" "${name}.out"; then
    echo "FAIL: ${name} missing pattern '$pat'"
    cat "${name}.out"
    exit 1
  fi
}

check_err tv_void_kw "cannot create a type reference to the 'void' type" \
  "module m; var type(void) x; endmodule"

check_err tv_void_fn "cannot create a type reference to the 'void' type" \
  "function void f; endfunction
module m; var type(f) x; endmodule"

check_err tv_void_mem "cannot create a type reference to the 'void' type" \
  "module m;
  union tagged { void empty; int val; } u;
  var type(u.empty) x;
endmodule"
