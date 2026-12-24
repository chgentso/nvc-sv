set -x

# IEEE 1800-2017 11.7 / 20.5: conversion system functions require exactly
# 1 argument of compatible type instead of crashing during lowering.

check_err() {
  name="$1"
  pat="$2"
  body="$3"
  cat > "${name}.sv" <<EOF
module ${name};
  initial begin
    ${body}
  end
endmodule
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

check_err conv_signed_0 "requires 1 argument" "void'(\$signed());"
check_err conv_unsigned_real "must be an integral expression" "void'(\$unsigned(3.14));"
check_err conv_itor_0 "requires 1 argument" "void'(\$itor());"
check_err conv_rtoi_0 "requires 1 argument" "void'(\$rtoi());"
