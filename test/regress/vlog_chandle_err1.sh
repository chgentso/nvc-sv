set -x

# IEEE 1800-2017 6.14 / 7.3: chandle variables cannot be used in continuous
# assignments, event controls, or untagged unions.

check_err() {
  name="$1"
  pat="$2"
  body="$3"
  cat > "${name}.sv" <<EOF
module ${name};
  ${body}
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

check_err ch_assign "chandle cannot be driven by a continuous assignment" \
  "chandle a, b; assign a = b;"

check_err ch_event "chandle cannot be used in an event expression" \
  "chandle a; always @(a) begin end"

check_err ch_union "chandle cannot be a member of an untagged union" \
  "union { chandle a; int b; } u;"
