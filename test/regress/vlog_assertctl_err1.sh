set -x

# IEEE 1800-2017 20.12: $assertcontrol requires at least 1 argument, and the
# control/level arguments of assertion control tasks must be integral
# expressions (not unpacked/dynamic arrays).

check_err() {
  name="$1"
  pat="$2"
  body="$3"
  cat > "${name}.sv" <<EOF
module ${name};
  int dyn[];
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

check_err actl_empty "requires at least 1 argument" "\$assertcontrol();"
check_err actl_dyn "must be an integral expression" "\$assertfailon(dyn);"
check_err actl_lvl_dyn "must be an integral expression" "\$assertcontrol(1, 2, 3, dyn);"
