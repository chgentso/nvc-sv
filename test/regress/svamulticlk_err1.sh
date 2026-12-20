set -x

# Illegal multi-clock sequence constructs (IEEE 1800-2017 16.13.1) must
# produce clean LRM errors instead of silently misbehaving or crashing.

check_err() {
  name="$1"
  pat="$2"
  body="$3"
  cat > "${name}.sv" <<EOF
module ${name};
  logic c1 = 0, c2 = 0, a = 1, b = 1;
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

check_err mc_bad_dly "requires ##0 or ##1" \
  "assert property (@(posedge c1) a ##2 @(posedge c2) b);"

check_err mc_bad_empty "cannot match the empty word" \
  "assert property (@(posedge c1) a ##1 @(posedge c2) b[*0:1]);"

check_err mc_bad_intersect "differently clocked sequences" \
  "assert property ((@(posedge c1) a) intersect (@(posedge c2) b));"

check_err mc_bad_throughout "differently clocked sequences" \
  "assert property (@(posedge c1) a throughout (@(posedge c2) b));"
